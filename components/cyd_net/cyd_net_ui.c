/* Màn LVGL chọn Wi-Fi: quét, chọn mạng, nhập mật khẩu, Join. Tự mở khi cyd_net_setup_needed().
 * Phụ thuộc cyd_ui (LVGL). Mọi hàm gọi dưới cyd_lock hoặc trong callback/timer LVGL. */
#include <string.h>
#include "cyd_net.h"
#include "cyd_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define NAP 16
static lv_obj_t *s_wf, *s_list, *s_title, *s_pw, *s_join, *s_foot, *s_parent, *s_ta;
static lv_obj_t *(*s_get_kb)(void);
static void (*s_close)(void);
static char s_ssid[33];
static volatile bool s_busy, s_done;
static cyd_net_ap_t s_aps[NAP];
static int s_nap;
static bool s_auto_done;

static void pick_cb(lv_event_t *e);

static void scan_task(void *a)
{
    static cyd_net_ap_t tmp[NAP];
    int n = cyd_net_scan(tmp, NAP);
    memcpy(s_aps, tmp, sizeof(tmp));
    s_nap = n;
    s_busy = false;
    s_done = true;
    vTaskDelete(NULL);
}

static void do_scan(void)
{
    if (s_busy) return;
    s_busy = true;
    lv_label_set_text(s_title, "Scanning...");
    xTaskCreate(scan_task, "wfscan", 4096, NULL, 3, NULL);
}

static void build(void);

void cyd_net_ui_show(bool on)
{
    if (!on) {
        if (s_wf) { lv_obj_del(s_wf); s_wf = NULL; }   /* huỷ hẳn: trả RAM */
        if (s_close) s_close();                        /* gọi sau khi huỷ: tool dựng lại bố cục / bàn phím */
        return;
    }
    if (s_wf) return;
    if (!cyd_heap_ok(6 * 1024, 16 * 1024)) return;
    build();
    s_ssid[0] = 0;
    do_scan();
}

static void pick_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    strncpy(s_ssid, s_aps[i].ssid, 32);
    lv_label_set_text_fmt(s_title, "Password for %s", s_ssid);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_foot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_pw, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_join, LV_OBJ_FLAG_HIDDEN);
    lv_textarea_set_text(s_pw, "");
    if (s_get_kb) {
        lv_obj_t *kb = s_get_kb();     /* tool tạo bàn phím theo nhu cầu */
        if (kb) {
            lv_keyboard_set_textarea(kb, s_pw);
            lv_obj_clear_flag(kb, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(kb);
        }
    }
}

static void join_cb(lv_event_t *e)
{
    if (!s_ssid[0]) return;
    cyd_net_connect(s_ssid, lv_textarea_get_text(s_pw));
    cyd_net_ui_show(false);
}

static void scan_cb(lv_event_t *e) { do_scan(); }
static void back_cb(lv_event_t *e) { cyd_net_ui_show(false); }
static void open_cb(lv_event_t *e) { cyd_net_ui_show(true); }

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

lv_obj_t *cyd_net_ui_button(lv_obj_t *parent, int x, int y, int w, int h)
{
    return mkbtn(parent, "WiFi", x, y, w, h, open_cb);
}

static void tick_cb(lv_timer_t *t)
{
    if (!s_parent) return;
    if (cyd_net_setup_needed() && !s_auto_done) { s_auto_done = true; cyd_net_ui_show(true); }
    if (!cyd_net_setup_needed()) s_auto_done = false;
    if (s_done && s_wf) {
        s_done = false;
        lv_obj_clean(s_list);
        for (int i = 0; i < s_nap; i++) {
            char tx[64];
            snprintf(tx, sizeof(tx), "%s  (%d dBm)", s_aps[i].ssid, s_aps[i].rssi);
            lv_obj_t *b = lv_list_add_btn(s_list, LV_SYMBOL_WIFI, tx);
            lv_obj_set_user_data(b, (void *)(intptr_t)i);
            lv_obj_add_event_cb(b, pick_cb, LV_EVENT_CLICKED, NULL);
        }
        if (!s_nap) lv_list_add_text(s_list, "No networks found");
        lv_label_set_text(s_title, "Select network");
    }
    if (s_wf) {
        if (cyd_net_ap_active()) lv_label_set_text(s_foot, "AP open: join it, then http://192.168.4.1/");
        else lv_label_set_text(s_foot, cyd_net_status());
    }
}

void cyd_net_ui_bind_keyboard(lv_obj_t *(*get_kb)(void), lv_obj_t *ta_restore, void (*on_close)(void))
{
    s_get_kb = get_kb;
    s_ta = ta_restore;
    s_close = on_close;
}

static void build(void)
{
    lv_obj_t *parent = s_parent;
    s_wf = lv_obj_create(parent);
    lv_obj_set_size(s_wf, 320, 240);
    lv_obj_set_pos(s_wf, 0, 0);
    lv_obj_set_style_radius(s_wf, 0, 0);
    lv_obj_set_style_pad_all(s_wf, 0, 0);
    mkbtn(s_wf, "Back", 4, 4, 56, 28, back_cb);
    mkbtn(s_wf, "Rescan", 252, 4, 64, 28, scan_cb);
    s_title = lv_label_create(s_wf);
    lv_obj_set_pos(s_title, 66, 10);
    lv_obj_set_width(s_title, 182);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    s_list = lv_list_create(s_wf);
    lv_obj_set_pos(s_list, 4, 38);
    lv_obj_set_size(s_list, 312, 170);
    s_foot = lv_label_create(s_wf);
    lv_obj_set_pos(s_foot, 4, 214);
    lv_obj_set_width(s_foot, 312);
    lv_label_set_long_mode(s_foot, LV_LABEL_LONG_DOT);
    s_pw = lv_textarea_create(s_wf);
    lv_textarea_set_one_line(s_pw, true);
    lv_textarea_set_placeholder_text(s_pw, "Password");
    lv_obj_set_pos(s_pw, 4, 38);
    lv_obj_set_size(s_pw, 248, 40);
    s_join = mkbtn(s_wf, "Join", 256, 38, 60, 40, join_cb);
    lv_obj_add_flag(s_pw, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_join, LV_OBJ_FLAG_HIDDEN);
}

/* Chỉ ghi nhớ parent + tạo timer; màn được dựng khi mở và huỷ khi đóng. */
lv_obj_t *cyd_net_ui_create(lv_obj_t *parent)
{
    s_parent = parent;
    lv_timer_create(tick_cb, 250, NULL);
    return NULL;
}
