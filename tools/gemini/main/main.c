/*
 * gemini: hỏi Gemini AI bằng chữ -> câu trả lời hiện trên LCD trước, rồi phát tiếng ra loa CYD (GPIO26 DAC).
 * Nhập: bàn phím cảm ứng hoặc trang web http://cyd-gemini.local/ ; cài Wi-Fi/API key qua web hoặc serial
 * (xem settings.c). Chữ trên màn hình là tiếng Anh/không dấu.
 */
#include <string.h>
#include "app.h"
#include "cyd.h"
#include "esp_log.h"

static lv_obj_t *s_status, *s_panel, *s_ans, *s_ta, *s_send, *s_kb;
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

static void tick_cb(lv_timer_t *t)
{
    char ip[16];
    const char *st = gemini_status();
    uint32_t seq = gemini_answer(s_buf, sizeof(s_buf));
    if (strcmp(st, s_last_status)) {
        strncpy(s_last_status, st, sizeof(s_last_status) - 1);
        net_ip(ip, sizeof(ip));
        lv_label_set_text_fmt(s_status, "%s | %s", st, ip);
    }
    if (seq != s_seq_shown) {
        s_seq_shown = seq;
        lv_label_set_text(s_ans, s_buf[0] ? s_buf : "Type a question below.");
        lv_obj_scroll_to_y(s_panel, LV_COORD_MAX, LV_ANIM_OFF);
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
    lv_obj_set_width(s_status, 215);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_status, "Starting");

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
}
