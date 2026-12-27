/*
 * gemini: hỏi Gemini AI bằng chữ -> câu trả lời hiện trên LCD trước, rồi phát tiếng ra loa CYD (cyd_audio).
 * Wi-Fi/AP/web/chọn Wi-Fi là cyd_net; cài đặt là cyd_settings; lệnh serial qua cyd_link (cmds.c).
 * Chữ trên màn hình là tiếng Anh/không dấu.
 */
#include <string.h>
#include "app.h"
#include "cyd.h"
#include "cyd_link.h"
#include "cyd_settings.h"
#include "cyd_sys.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static lv_obj_t *s_status, *s_panel, *s_ans, *s_ta, *s_send, *s_kb;
static size_t s_shown;
static bool s_ans_hint;
static char s_last_status[48];
static volatile uint32_t s_ticks __attribute__((unused));

static void ta_cb(lv_event_t *e);

/* Bàn phím tạo theo nhu cầu và huỷ khi xong (trả ~vài KB RAM) */
static lv_obj_t *kb_get(void)
{
    if (s_kb) return s_kb;
    if (!cyd_heap_ok(6 * 1024, 16 * 1024)) return NULL;
    s_kb = lv_keyboard_create(lv_scr_act());
    lv_obj_set_size(s_kb, 320, 150);
    lv_keyboard_set_textarea(s_kb, s_ta);
    lv_obj_add_event_cb(s_kb, ta_cb, LV_EVENT_ALL, NULL);
    return s_kb;
}

static void kb_drop(void)
{
    if (s_kb) { lv_obj_del_async(s_kb); s_kb = NULL; }
}

static void layout_main(void)
{
    lv_obj_clear_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    kb_drop();
    lv_obj_set_pos(s_ta, 4, 196);
    lv_obj_set_pos(s_send, 256, 196);
}

static void layout_typing(void)
{
    gemini_preconnect();                 /* nối trước phiên Live lúc người dùng bắt đầu gõ */
    if (!kb_get()) return;
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(s_ta, 4, 34);
    lv_obj_set_pos(s_send, 256, 34);
}

static void do_send(void)
{
    const char *q = lv_textarea_get_text(s_ta);
    if (*q && gemini_ask(q)) {
        lv_textarea_set_text(s_ta, "");
        layout_main();
    }
}

static void ta_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_FOCUSED) layout_typing();
    else if (c == LV_EVENT_READY) do_send();
    else if (c == LV_EVENT_CANCEL) layout_main();
}

static void send_cb(lv_event_t *e) { do_send(); }

static void tick_cb(lv_timer_t *t)
{
    static bool wdt;
    if (!wdt) { wdt = true; esp_task_wdt_add(NULL); }   /* task LVGL bị treo >5 s -> WDT báo */
    esp_task_wdt_reset();
    s_ticks++;
    const char *top = cyd_heap_low() ? "Low memory" : !cyd_net_ready() ? cyd_net_status() : !cyd_set_has(NS, "key") ? "No API key" : gemini_status();
    if (strcmp(top, s_last_status)) {
        strncpy(s_last_status, top, sizeof(s_last_status) - 1);
        lv_label_set_text(s_status, top);
    }
    /* Chỉ nối phần chữ mới vào label (không set_text cả câu mỗi lần): khung hình nhẹ khi chữ đang về */
    size_t len = gemini_answer_len();
    if (len < s_shown) {                                  /* câu mới: xoá */
        s_shown = 0;
        lv_label_set_text(s_ans, "");
    }
    if (len > s_shown) {
        char part[160];
        size_t n = gemini_answer_part(s_shown, part, sizeof(part));
        if (n) {
            if (s_shown == 0) lv_label_set_text(s_ans, part);
            else lv_label_ins_text(s_ans, LV_LABEL_POS_LAST, part);
            s_shown += n;
            lv_obj_scroll_to_y(s_panel, LV_COORD_MAX, LV_ANIM_OFF);
        }
    } else if (len == 0 && s_shown == 0 && !s_ans_hint) {
        s_ans_hint = true;
        lv_label_set_text(s_ans, "Type a question below.");
    }
}

#if CONFIG_GEMINI_HEARTBEAT
/* Nhịp tim 2 s: heap, LVGL còn sống không (tick_cb), pool LVGL, stack high-water của các task */
static void heartbeat(void *arg)
{
    static const char *names[] = { "lvgl", "gemini", "net", "cydlink", "httpd", "websocket_task", "tiT", "wifi", "main", "hb", "sys_evt", "dns", "wfscan" };
    uint32_t last = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        lv_mem_monitor_t m = { 0 };
        bool got = cyd_lock(500);
        if (got) { lv_mem_monitor(&m); cyd_unlock(); }
        char hw[200] = "";
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            TaskHandle_t t = xTaskGetHandle(names[i]);
            if (t) snprintf(hw + strlen(hw), sizeof(hw) - strlen(hw), " %s=%u", names[i], (unsigned)uxTaskGetStackHighWaterMark(t));
        }
        ESP_LOGW("hb", "ticks+%u lock=%s | heap %u min %u big %u | %s | hwm:%s",
                 (unsigned)(s_ticks - last), got ? "ok" : "BLOCKED",
                 (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), gemini_status(), hw);
        last = s_ticks;
    }
}
#endif

void app_main(void)
{
    ESP_ERROR_CHECK(cyd_init("gemini"));
    cyd_lock(-1);
    lv_obj_t *scr = lv_scr_act();
    cyd_launcher_button(scr);
    s_status = lv_label_create(scr);
    lv_obj_set_pos(s_status, 100, 10);
    lv_obj_set_width(s_status, 160);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_status, "Starting");
    cyd_net_ui_button(scr, 264, 4, 52, 26);

    s_panel = lv_obj_create(scr);
    lv_obj_set_pos(s_panel, 4, 34);
    lv_obj_set_size(s_panel, 312, 156);
    s_ans = lv_label_create(s_panel);
    lv_obj_set_width(s_ans, 290);
    lv_label_set_long_mode(s_ans, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_ans, &lv_font_montserrat_16, 0);
    lv_label_set_text(s_ans, "Type a question below.");
    s_ans_hint = true;

    s_ta = lv_textarea_create(scr);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_placeholder_text(s_ta, "Ask Gemini...");
    lv_textarea_set_max_length(s_ta, 250);
    lv_obj_set_size(s_ta, 248, 40);
    lv_obj_add_event_cb(s_ta, ta_cb, LV_EVENT_ALL, NULL);
    s_send = lv_btn_create(scr);
    lv_obj_set_size(s_send, 60, 40);
    lv_obj_add_event_cb(s_send, send_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(s_send);
    lv_label_set_text(l, "Send");
    lv_obj_center(l);

    cyd_net_ui_create(scr);
    cyd_net_ui_bind_keyboard(kb_get, s_ta, layout_main);
    layout_main();
    lv_timer_create(tick_cb, 200, NULL);
    cyd_unlock();

    ESP_ERROR_CHECK(cyd_link_start(&(cyd_link_cfg_t){.id = "gemini", .line = cmds_line}));
    gemini_start();
    cyd_net_cfg_t nc = gemini_web_cfg();
    cyd_net_start(&nc);
#if CONFIG_GEMINI_HEARTBEAT
    xTaskCreate(heartbeat, "hb", 3072, NULL, 2, NULL);
#endif
}
