/*
 * gemini: hỏi Gemini AI bằng chữ -> câu trả lời hiện trên LCD trước, rồi phát tiếng ra loa CYD (GPIO26 DAC).
 * Nhập: bàn phím cảm ứng hoặc trang web http://cyd-gemini.local/ ; cài Wi-Fi/API key qua web hoặc serial
 * (xem settings.c). Chữ trên màn hình là tiếng Anh/không dấu.
 */
#include <string.h>
#include "app.h"
#include "cyd.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static lv_obj_t *s_status, *s_panel, *s_ans, *s_ta, *s_send, *s_kb;
static lv_obj_t *s_wf, *s_wf_list, *s_wf_title, *s_wf_pw, *s_wf_conn, *s_wf_foot;
static char s_wf_ssid[33];
static volatile bool s_scan_busy, s_scan_done;
static net_ap_t s_aps[16];
static int s_nap;
static bool s_auto_done;
static uint32_t s_seq_shown = ~0u;
static char s_buf[3100], s_last_status[48];

static void layout(bool typing)
{
    if (typing) {
        lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(s_ta, 4, 34);
        lv_obj_set_pos(s_send, 256, 34);
    } else {
        lv_obj_clear_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(s_ta, 4, 196);
        lv_obj_set_pos(s_send, 256, 196);
    }
}

static void wf_show(bool on);
static void wf_pick_cb(lv_event_t *e);

static void do_send(void)
{
    const char *q = lv_textarea_get_text(s_ta);
    if (*q && gemini_ask(q)) {
        lv_textarea_set_text(s_ta, "");
        layout(false);
    }
}

static void ta_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_FOCUSED) layout(true);
    else if (c == LV_EVENT_READY) do_send();
    else if (c == LV_EVENT_CANCEL) layout(false);
}

static void send_cb(lv_event_t *e) { do_send(); }

static void scan_task(void *a)
{
    static net_ap_t tmp[16];
    int n = net_scan(tmp, 16);
    memcpy(s_aps, tmp, sizeof(tmp));
    s_nap = n;
    s_scan_busy = false;
    s_scan_done = true;
    vTaskDelete(NULL);
}

static void wf_scan(void)
{
    if (s_scan_busy) return;
    s_scan_busy = true;
    lv_label_set_text(s_wf_title, "Scanning...");
    xTaskCreate(scan_task, "scan", 4096, NULL, 3, NULL);
}

static void wf_pick_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    strncpy(s_wf_ssid, s_aps[i].ssid, 32);
    lv_label_set_text_fmt(s_wf_title, "Password for %s", s_wf_ssid);
    lv_obj_add_flag(s_wf_list, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_wf_foot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_wf_pw, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_wf_conn, LV_OBJ_FLAG_HIDDEN);
    lv_textarea_set_text(s_wf_pw, "");
    lv_keyboard_set_textarea(s_kb, s_wf_pw);
    lv_obj_clear_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}

static void wf_connect_cb(lv_event_t *e)
{
    if (!s_wf_ssid[0]) return;
    net_connect(s_wf_ssid, lv_textarea_get_text(s_wf_pw));
    wf_show(false);
}

static void wf_scan_cb(lv_event_t *e) { wf_scan(); }
static void wf_back_cb(lv_event_t *e) { wf_show(false); }
static void wf_open_cb(lv_event_t *e) { wf_show(true); }

static void wf_show(bool on)
{
    if (!on) {
        lv_obj_add_flag(s_wf, LV_OBJ_FLAG_HIDDEN);
        lv_keyboard_set_textarea(s_kb, s_ta);
        layout(false);
        return;
    }
    lv_obj_clear_flag(s_wf, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_wf_list, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_wf_foot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_wf_pw, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_wf_conn, LV_OBJ_FLAG_HIDDEN);
    s_wf_ssid[0] = 0;
    wf_scan();
}

static lv_obj_t *mkbtn(lv_obj_t *p, const char *t, int x, int y, int w, int h, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_btn_create(p);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, t);
    lv_obj_center(l);
    return b;
}

static volatile uint32_t s_ticks;

static void tick_cb(lv_timer_t *t)
{
    static bool wdt;
    if (!wdt) { wdt = true; esp_task_wdt_add(NULL); }   /* task LVGL bị treo >5 s -> WDT báo */
    esp_task_wdt_reset();
    s_ticks++;
    char ip[16];
    const char *st = gemini_status();
    uint32_t seq = gemini_answer(s_buf, sizeof(s_buf));
    const char *top = !net_ready() ? net_status() : !settings_has("key") ? "No API key" : st;
    if (strcmp(top, s_last_status)) {
        strncpy(s_last_status, top, sizeof(s_last_status) - 1);
        lv_label_set_text(s_status, top);
    }
    (void)ip;
    if (net_setup_needed() && !s_auto_done) { s_auto_done = true; wf_show(true); }
    if (!net_setup_needed()) s_auto_done = false;
    if (s_scan_done) {
        s_scan_done = false;
        lv_obj_clean(s_wf_list);
        for (int i = 0; i < s_nap; i++) {
            char t[64];
            snprintf(t, sizeof(t), "%s  (%d dBm)", s_aps[i].ssid, s_aps[i].rssi);
            lv_obj_t *b = lv_list_add_btn(s_wf_list, LV_SYMBOL_WIFI, t);
            lv_obj_set_user_data(b, (void *)(intptr_t)i);
            lv_obj_add_event_cb(b, wf_pick_cb, LV_EVENT_CLICKED, NULL);
        }
        if (!s_nap) lv_list_add_text(s_wf_list, "No networks found");
        lv_label_set_text(s_wf_title, "Select network");
    }
    if (!lv_obj_has_flag(s_wf, LV_OBJ_FLAG_HIDDEN)) {
        lv_label_set_text_fmt(s_wf_foot, net_ap_active() ? "AP %s: http://192.168.4.1/" : "%s", net_ap_active() ? AP_SSID : net_status());
    }
    if (seq != s_seq_shown) {
        s_seq_shown = seq;
        lv_label_set_text(s_ans, s_buf[0] ? s_buf : "Type a question below.");
        lv_obj_scroll_to_y(s_panel, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

/* Nhịp tim 2 s: heap, trạng thái, LVGL còn sống không (tick_cb), bộ nhớ pool LVGL */
static void heartbeat(void *arg)
{
    uint32_t last = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        lv_mem_monitor_t m = { 0 };
        bool got = cyd_lock(500);
        if (got) { lv_mem_monitor(&m); cyd_unlock(); }
        ESP_LOGI("hb", "ui_ticks+%u lock=%s lvmem free=%u big=%u used%%=%u | heap %u min %u | %s",
                 (unsigned)(s_ticks - last), got ? "ok" : "BLOCKED", (unsigned)m.free_size,
                 (unsigned)m.free_biggest_size, (unsigned)m.used_pct,
                 (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(), gemini_status());
        last = s_ticks;
    }
}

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

    mkbtn(scr, "WiFi", 264, 4, 52, 26, wf_open_cb);

    s_panel = lv_obj_create(scr);
    lv_obj_set_pos(s_panel, 4, 34);
    lv_obj_set_size(s_panel, 312, 156);
    s_ans = lv_label_create(s_panel);
    lv_obj_set_width(s_ans, 290);
    lv_label_set_long_mode(s_ans, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_ans, &lv_font_montserrat_16, 0);
    lv_label_set_text(s_ans, "Type a question below.");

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

    s_wf = lv_obj_create(scr);
    lv_obj_set_size(s_wf, 320, 240);
    lv_obj_set_pos(s_wf, 0, 0);
    lv_obj_set_style_radius(s_wf, 0, 0);
    lv_obj_set_style_pad_all(s_wf, 0, 0);
    mkbtn(s_wf, "Back", 4, 4, 56, 28, wf_back_cb);
    mkbtn(s_wf, "Rescan", 252, 4, 64, 28, wf_scan_cb);
    s_wf_title = lv_label_create(s_wf);
    lv_obj_set_pos(s_wf_title, 66, 10);
    lv_obj_set_width(s_wf_title, 182);
    lv_label_set_long_mode(s_wf_title, LV_LABEL_LONG_DOT);
    s_wf_list = lv_list_create(s_wf);
    lv_obj_set_pos(s_wf_list, 4, 38);
    lv_obj_set_size(s_wf_list, 312, 170);
    s_wf_foot = lv_label_create(s_wf);
    lv_obj_set_pos(s_wf_foot, 4, 214);
    lv_obj_set_width(s_wf_foot, 312);
    lv_label_set_long_mode(s_wf_foot, LV_LABEL_LONG_DOT);
    s_wf_pw = lv_textarea_create(s_wf);
    lv_textarea_set_one_line(s_wf_pw, true);
    lv_textarea_set_password_mode(s_wf_pw, false);
    lv_textarea_set_placeholder_text(s_wf_pw, "Password");
    lv_obj_set_pos(s_wf_pw, 4, 38);
    lv_obj_set_size(s_wf_pw, 248, 40);
    s_wf_conn = mkbtn(s_wf, "Join", 256, 38, 60, 40, wf_connect_cb);
    lv_obj_add_flag(s_wf, LV_OBJ_FLAG_HIDDEN);

    s_kb = lv_keyboard_create(scr);
    lv_obj_set_size(s_kb, 320, 150);
    lv_keyboard_set_textarea(s_kb, s_ta);
    lv_obj_add_event_cb(s_kb, ta_cb, LV_EVENT_ALL, NULL);
    layout(false);
    lv_timer_create(tick_cb, 250, NULL);
    cyd_unlock();

    serial_start();
    gemini_start();
    net_start();
    xTaskCreate(heartbeat, "hb", 3072, NULL, 2, NULL);
}
