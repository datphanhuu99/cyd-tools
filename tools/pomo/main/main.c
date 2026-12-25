/*
 * pomo: đồng hồ Pomodoro có mèo cho CYD.
 *  - làm việc / nghỉ ngắn / nghỉ dài theo cài đặt; hết giờ: mèo nhảy, LED nháy, phát nhạc (loa cổng SPEAK, IO26)
 *  - giờ thật lấy qua Wi-Fi (NTP), chỉ bật Wi-Fi lúc đồng bộ
 * Cài đặt lưu NVS "pomo"; chưa lưu thì lấy mặc định từ /sd/config.json mục "pomo".
 */
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "cat.h"
#include "cyd.h"
#include "cyd_link.h"
#include "esp_timer.h"
#include "music.h"
#include "net.h"
#include "nvs.h"
#include "pomo.h"
#include "tune.h"

#define WAV_DIR CYD_SD_MOUNT "/pomo"
#define WAV_MAX 12

typedef struct {
    uint8_t ver, volume, tune;
    pomo_cfg_t t;
    char wav[32]; /* tên file trong /sd/pomo; rỗng = giai điệu dựng sẵn */
} cfg_t;
#define CFG_VER 1

static cfg_t s_cfg;
static pomo_t s_p;
static char s_ssid[33], s_pass[65];
static bool s_preview; /* đang nghe thử, không phải báo giờ */

static lv_obj_t *s_cat, *s_say, *s_arc, *s_time, *s_phase, *s_dots, *s_clock, *s_date, *s_go, *s_zzz;
static lv_obj_t *s_set, *s_wifi, *s_kb; /* bảng: tạo khi mở, xoá khi đóng */
static lv_obj_t *s_music_dd, *s_ssid_dd, *s_pass_ta, *s_wifi_lbl, *s_auto_cb;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* ---------- lưu cài đặt ---------- */
static uint8_t cfg_u8(const char *k, int def, int lo, int hi)
{
    int v = cyd_cfg_int(k, def);
    return v < lo ? lo : v > hi ? hi : v;
}

static bool in(int v, int lo, int hi) { return v >= lo && v <= hi; }

static void cfg_load(void)
{
    nvs_handle_t h;
    cfg_t c;
    size_t n = sizeof c;
    bool ok = false;
    strlcpy(s_ssid, cyd_cfg_str("wifi_ssid", ""), sizeof s_ssid);
    strlcpy(s_pass, cyd_cfg_str("wifi_pass", ""), sizeof s_pass);
    if (nvs_open("pomo", NVS_READONLY, &h) == ESP_OK) {
        ok = nvs_get_blob(h, "cfg", &c, &n) == ESP_OK && n == sizeof c && c.ver == CFG_VER && c.volume <= 10 &&
             c.tune < TUNE_COUNT && in(c.t.work, 1, 120) && in(c.t.brk, 1, 60) && in(c.t.lbrk, 1, 90) &&
             in(c.t.rounds, 1, 8);
        char a[sizeof s_ssid], b[sizeof s_pass];
        size_t na = sizeof a, nb = sizeof b;
        if (nvs_get_str(h, "ssid", a, &na) == ESP_OK && nvs_get_str(h, "pass", b, &nb) == ESP_OK) {
            strcpy(s_ssid, a);
            strcpy(s_pass, b);
        }
        nvs_close(h);
    }
    if (!ok) {
        memset(&c, 0, sizeof c);
        c.ver = CFG_VER;
        c.volume = cfg_u8("volume", 6, 0, 10);
        c.tune = cfg_u8("tune", 0, 0, TUNE_COUNT - 1);
        c.t.work = cfg_u8("work", 25, 1, 120);
        c.t.brk = cfg_u8("short", 5, 1, 60);
        c.t.lbrk = cfg_u8("long", 15, 1, 90);
        c.t.rounds = cfg_u8("rounds", 4, 1, 8);
        c.t.autostart = cyd_cfg_int("auto", 1) != 0;
        strlcpy(c.wav, cyd_cfg_str("wav", ""), sizeof c.wav);
    }
    c.wav[sizeof c.wav - 1] = 0;
    s_cfg = c;
}

static void cfg_save(void)
{
    nvs_handle_t h;
    if (nvs_open("pomo", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "cfg", &s_cfg, sizeof s_cfg);
    nvs_set_str(h, "ssid", s_ssid);
    nvs_set_str(h, "pass", s_pass);
    esp_err_t e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) cyd_log_printf("luu cai dat loi: %s", esp_err_to_name(e));
}

/* ---------- nhạc ---------- */
static void play(void)
{
    char path[64];
    snprintf(path, sizeof path, WAV_DIR "/%s", s_cfg.wav);
    music_play(s_cfg.wav[0] ? path : NULL, s_cfg.tune, s_cfg.volume);
}

static void quiet(void)
{
    s_preview = false;
    music_stop();
    cyd_led(0, 0, 0);
}

/* ---------- màn chính ---------- */
static const char *say(void)
{
    if (s_p.state == ST_ALARM) return s_p.phase == PH_WORK ? "HET GIO! Nghi ngoi thoi!" : "Nghi xong! Lam tiep nao!";
    if (s_p.state == ST_PAUSE) return "Dang tam dung";
    if (s_p.state == ST_IDLE) return s_p.phase == PH_WORK ? "Meo~ Bat dau nhe?" : "Meo~ Nghi chua?";
    return s_p.phase == PH_WORK ? "Tap trung nao!" : s_p.phase == PH_SHORT ? "Nghi mat, uong nuoc" : "Dung day di dao!";
}

static void set_text(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void refresh(void)
{
    static const char *const PH[] = {"LAM VIEC", "NGHI NGAN", "NGHI DAI"};
    static const uint32_t COL[] = {0xff6b5e, 0x4fc38a, 0x5aa9f8};
    static int last_ph = -1;
    int64_t left = pomo_left(&s_p, now_ms()), len = pomo_length(&s_p);
    unsigned sec = (left + 999) / 1000; /* làm tròn lên: hiện 00:00 đúng lúc báo */
    char b[24];
    snprintf(b, sizeof b, "%02u:%02u", sec / 60, sec % 60);
    set_text(s_time, b);
    lv_arc_set_value(s_arc, left * 1000 / len);
    set_text(s_phase, PH[s_p.phase]);
    if (last_ph != (int)s_p.phase) {
        last_ph = s_p.phase;
        lv_obj_set_style_arc_color(s_arc, lv_color_hex(COL[last_ph]), LV_PART_INDICATOR);
        lv_obj_set_style_text_color(s_phase, lv_color_hex(COL[last_ph]), 0);
    }
    snprintf(b, sizeof b, "%u/%u  (%u)", s_p.done, s_p.cfg.rounds, s_p.total);
    set_text(s_dots, b);
    set_text(s_say, say());
    set_text(s_go, s_p.state == ST_ALARM   ? LV_SYMBOL_OK " OK"
                   : s_p.state == ST_RUN   ? LV_SYMBOL_PAUSE " Dung"
                   : s_p.state == ST_PAUSE ? LV_SYMBOL_PLAY " Tiep"
                                           : LV_SYMBOL_PLAY " Bat dau");
    bool sleep = s_p.state == ST_RUN && s_p.phase != PH_WORK;
    cat_set_mood(s_cat, s_p.state == ST_ALARM ? CAT_ALARM : sleep ? CAT_SLEEP : s_p.state == ST_RUN ? CAT_WORK : CAT_IDLE);
    set_text(s_zzz, sleep ? "z Z" : s_p.state == ST_ALARM ? LV_SYMBOL_AUDIO " " LV_SYMBOL_BELL : "");
}

static void clock_refresh(void)
{
    static const char *const ERR[] = {[NET_NOCFG] = "Chua co Wi-Fi", [NET_SCAN] = "Quet Wi-Fi...", [NET_CONNECT] = "Noi Wi-Fi...",
                                      [NET_NTP] = "Lay gio...",      [NET_OK] = "",                 [NET_ERR_WIFI] = "Loi Wi-Fi",
                                      [NET_ERR_NTP] = "Loi lay gio"};
    char b[24];
    if (net_time_valid()) {
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(b, sizeof b, "%H:%M:%S", &tm);
        set_text(s_clock, b);
        strftime(b, sizeof b, "%d/%m/%Y", &tm);
        set_text(s_date, b);
    } else {
        set_text(s_clock, "--:--");
        set_text(s_date, ERR[net_state()]);
    }
    if (s_wifi) {
        snprintf(b, sizeof b, "%s", net_state() == NET_OK ? "Da cap nhat gio" : ERR[net_state()]);
        set_text(s_wifi_lbl, b);
        char list[512];
        if (net_scan_result(list, sizeof list)) {
            lv_dropdown_set_options(s_ssid_dd, list[0] ? list : "(khong thay mang)");
            /* chọn lại mạng đang dùng nếu có trong danh sách */
            int i = 0;
            char *sv;
            for (char *s = strtok_r(list, "\n", &sv); s; s = strtok_r(NULL, "\n", &sv), i++)
                if (!strcmp(s, s_ssid)) lv_dropdown_set_selected(s_ssid_dd, i);
        }
    }
}

static void wifi_close_cb(lv_event_t *e);
static void set_close_cb(lv_event_t *e);

static void tick_cb(lv_timer_t *t)
{
    static uint8_t n;
    state_t was = s_p.state;
    n++;
    if (pomo_tick(&s_p, now_ms())) {
        cyd_log_printf("het gio pha %d, xong %u", s_p.phase, s_p.total);
        /* đang mở cài đặt: lưu + đóng để thấy mèo và nút OK */
        if (s_wifi) wifi_close_cb(NULL);
        if (s_set) set_close_cb(NULL);
        s_preview = false;
        play();
    } else if (was == ST_ALARM && s_p.state != ST_ALARM) {
        quiet(); /* báo đủ lâu mà không ai bấm */
    }
    if (s_p.state == ST_ALARM) {
        bool on = n / 3 % 2;
        cyd_led(on, 0, !on);
    }
    refresh();
    if (n % (s_p.state == ST_ALARM ? 3 : 5) == 0) cat_step(s_cat);
    if (n % 5 == 0) clock_refresh();
}

static void go_cb(lv_event_t *e)
{
    if (s_p.state == ST_ALARM || s_preview) quiet();
    pomo_toggle(&s_p, now_ms());
    refresh();
}

static void cat_cb(lv_event_t *e)
{
    if (s_p.state == ST_ALARM) go_cb(e); /* chạm mèo = tắt báo */
}

static void skip_cb(lv_event_t *e)
{
    quiet();
    pomo_skip(&s_p, now_ms());
    refresh();
}

static void reset_cb(lv_event_t *e)
{
    quiet();
    pomo_reset(&s_p);
    refresh();
}

/* ---------- tiện ích dựng giao diện ---------- */
static lv_obj_t *mk_btn(lv_obj_t *p, const char *txt, int w, int h, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_btn_create(p);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_pad_hor(b, 2, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

static lv_obj_t *mk_label(lv_obj_t *p, const char *txt, const lv_font_t *f)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, txt);
    if (f) lv_obj_set_style_text_font(l, f, 0);
    return l;
}

static lv_obj_t *mk_panel(int h)
{
    lv_obj_t *p = lv_obj_create(lv_scr_act());
    lv_obj_set_size(p, CYD_HRES, h);
    lv_obj_align(p, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_radius(p, 0, 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_pad_all(p, 6, 0);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

/* ---------- Wi-Fi ---------- */
static void wifi_close_cb(lv_event_t *e)
{
    lv_obj_del_async(s_wifi);
    lv_obj_del_async(s_kb);
    s_wifi = s_kb = NULL;
}

static void wifi_join_cb(lv_event_t *e)
{
    char s[sizeof s_ssid];
    lv_dropdown_get_selected_str(s_ssid_dd, s, sizeof s);
    if (!s[0] || s[0] == '(') return;
    const char *pw = lv_textarea_get_text(s_pass_ta);
    /* để trống mật khẩu với mạng đang lưu = giữ mật khẩu cũ */
    if (pw[0] || strcmp(s, s_ssid)) strlcpy(s_pass, pw, sizeof s_pass);
    strlcpy(s_ssid, s, sizeof s_ssid);
    cfg_save();
    net_set_wifi(s_ssid, s_pass);
}

static void scan_cb(lv_event_t *e) { net_scan(); }

static void kb_cb(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_READY) wifi_join_cb(e);
    else if (c == LV_EVENT_CANCEL) wifi_close_cb(e);
}

static void wifi_open_cb(lv_event_t *e)
{
    if (s_wifi) return;
    s_wifi = mk_panel(120);
    s_ssid_dd = lv_dropdown_create(s_wifi);
    lv_obj_set_size(s_ssid_dd, 190, 34);
    lv_dropdown_set_options(s_ssid_dd, s_ssid[0] ? s_ssid : "(bam quet)");
    mk_btn(s_wifi, LV_SYMBOL_REFRESH, 46, 34, scan_cb, NULL);
    lv_obj_align(lv_obj_get_child(s_wifi, 1), LV_ALIGN_TOP_LEFT, 196, 0);
    lv_obj_align(mk_btn(s_wifi, LV_SYMBOL_CLOSE, 46, 34, wifi_close_cb, NULL), LV_ALIGN_TOP_RIGHT, 0, 0);
    s_pass_ta = lv_textarea_create(s_wifi);
    lv_textarea_set_one_line(s_pass_ta, true);
    lv_textarea_set_password_mode(s_pass_ta, true);
    lv_textarea_set_max_length(s_pass_ta, 64);
    lv_textarea_set_placeholder_text(s_pass_ta, "mat khau");
    lv_obj_set_width(s_pass_ta, 190);
    lv_obj_align(s_pass_ta, LV_ALIGN_TOP_LEFT, 0, 40);
    lv_obj_align(mk_btn(s_wifi, "Ket noi", 98, 34, wifi_join_cb, NULL), LV_ALIGN_TOP_RIGHT, 0, 41);
    s_wifi_lbl = mk_label(s_wifi, "", &lv_font_montserrat_12);
    lv_obj_align(s_wifi_lbl, LV_ALIGN_BOTTOM_LEFT, 0, 2);
    s_kb = lv_keyboard_create(lv_scr_act());
    lv_obj_set_size(s_kb, CYD_HRES, 120);
    lv_keyboard_set_textarea(s_kb, s_pass_ta);
    lv_obj_add_event_cb(s_kb, kb_cb, LV_EVENT_ALL, NULL);
    clock_refresh();
    net_scan();
}

/* ---------- cài đặt ---------- */
typedef struct { const char *name; uint8_t *v; uint8_t lo, hi, step; } num_t;
static const num_t NUMS[] = {{"Lam viec (phut)", &s_cfg.t.work, 1, 120, 5},
                             {"Nghi ngan", &s_cfg.t.brk, 1, 60, 1},
                             {"Nghi dai", &s_cfg.t.lbrk, 1, 90, 5},
                             {"So vong", &s_cfg.t.rounds, 1, 8, 1},
                             {"Am luong", &s_cfg.volume, 0, 10, 1}};
#define NNUM (sizeof NUMS / sizeof NUMS[0])
static lv_obj_t *s_num_lbl[NNUM];

static void num_cb(lv_event_t *e)
{
    int k = (int)(intptr_t)lv_event_get_user_data(e); /* ±(chỉ số + 1) */
    const num_t *n = &NUMS[abs(k) - 1];
    int v = *n->v, s = n->step;
    /* bội của bước, dưới một bước thì lùi từng 1: 1..5, 10, 15... */
    if (k > 0) v = v < s ? v + 1 : v - v % s + s;
    else v = v <= s ? v - 1 : v - (v % s ? v % s : s);
    *n->v = v < n->lo ? n->lo : v > n->hi ? n->hi : v;
    lv_label_set_text_fmt(s_num_lbl[abs(k) - 1], "%u", *n->v);
}

static void music_from_ui(void)
{
    uint16_t i = lv_dropdown_get_selected(s_music_dd);
    s_cfg.wav[0] = 0;
    if (i < TUNE_COUNT) {
        s_cfg.tune = i;
        return;
    }
    char b[sizeof s_cfg.wav];
    lv_dropdown_get_selected_str(s_music_dd, b, sizeof b);
    strcpy(s_cfg.wav, b);
}

static void preview_cb(lv_event_t *e)
{
    if (s_p.state == ST_ALARM) return;
    if (s_preview && music_playing()) {
        quiet();
        return;
    }
    music_from_ui();
    s_preview = true;
    play();
}

static void set_close_cb(lv_event_t *e)
{
    music_from_ui();
    s_cfg.t.autostart = lv_obj_has_state(s_auto_cb, LV_STATE_CHECKED);
    if (s_preview) quiet();
    cfg_save();
    pomo_set_cfg(&s_p, &s_cfg.t);
    lv_obj_del_async(s_set);
    s_set = NULL;
    refresh();
}

/* Danh sách: các bài dựng sẵn rồi tới file WAV trong /sd/pomo */
static void music_options(void)
{
    char o[TUNE_COUNT * 16 + WAV_MAX * sizeof s_cfg.wav];
    int n = TUNE_COUNT, sel = s_cfg.tune;
    o[0] = 0;
    for (int i = 0; i < TUNE_COUNT; i++) {
        if (i) strcat(o, "\n");
        strcat(o, TUNE_NAMES[i]);
    }
    DIR *d = cyd_sd_mounted() ? opendir(WAV_DIR) : NULL;
    struct dirent *e;
    while (d && n < TUNE_COUNT + WAV_MAX && (e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 5 || l >= sizeof s_cfg.wav || e->d_name[0] == '.' || strcasecmp(e->d_name + l - 4, ".wav")) continue;
        strcat(o, "\n");
        strcat(o, e->d_name);
        if (!strcmp(e->d_name, s_cfg.wav)) sel = n;
        n++;
    }
    if (d) closedir(d);
    lv_dropdown_set_options(s_music_dd, o);
    lv_dropdown_set_selected(s_music_dd, sel);
}

static void set_open_cb(lv_event_t *e)
{
    if (s_set || s_p.state == ST_ALARM) return;
    s_set = mk_panel(CYD_VRES);
    for (int i = 0; i < (int)NNUM; i++) {
        int y = i * 31;
        lv_obj_align(mk_label(s_set, NUMS[i].name, NULL), LV_ALIGN_TOP_LEFT, 4, y + 6);
        lv_obj_t *b[2] = {mk_btn(s_set, LV_SYMBOL_MINUS, 44, 28, num_cb, (void *)(intptr_t)-(i + 1)),
                          mk_btn(s_set, LV_SYMBOL_PLUS, 44, 28, num_cb, (void *)(intptr_t)(i + 1))};
        for (int k = 0; k < 2; k++) {
            lv_obj_align(b[k], LV_ALIGN_TOP_LEFT, k ? 216 : 126, y);
            lv_obj_add_event_cb(b[k], num_cb, LV_EVENT_LONG_PRESSED_REPEAT, (void *)(intptr_t)(k ? i + 1 : -(i + 1)));
        }
        s_num_lbl[i] = mk_label(s_set, "", NULL);
        lv_label_set_text_fmt(s_num_lbl[i], "%u", *NUMS[i].v);
        lv_obj_set_width(s_num_lbl[i], 46);
        lv_obj_set_style_text_align(s_num_lbl[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(s_num_lbl[i], LV_ALIGN_TOP_LEFT, 170, y + 6);
    }
    lv_obj_align(mk_btn(s_set, LV_SYMBOL_OK, 42, 60, set_close_cb, NULL), LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_align(mk_btn(s_set, LV_SYMBOL_WIFI, 42, 60, wifi_open_cb, NULL), LV_ALIGN_TOP_RIGHT, 0, 93);
    s_music_dd = lv_dropdown_create(s_set);
    lv_obj_set_size(s_music_dd, 210, 34);
    lv_dropdown_set_dir(s_music_dd, LV_DIR_TOP);
    lv_dropdown_set_symbol(s_music_dd, LV_SYMBOL_UP);
    lv_obj_align(s_music_dd, LV_ALIGN_TOP_LEFT, 0, 158);
    music_options();
    lv_obj_align(mk_btn(s_set, LV_SYMBOL_VOLUME_MAX " Thu", 90, 34, preview_cb, NULL), LV_ALIGN_TOP_RIGHT, 0, 158);
    s_auto_cb = lv_checkbox_create(s_set);
    lv_checkbox_set_text(s_auto_cb, "Tu sang pha ke neu khong bam");
    if (s_cfg.t.autostart) lv_obj_add_state(s_auto_cb, LV_STATE_CHECKED);
    lv_obj_align(s_auto_cb, LV_ALIGN_TOP_LEFT, 2, 202);
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    cyd_launcher_button(scr);
    s_date = mk_label(scr, "", &lv_font_montserrat_12);
    lv_obj_align(s_date, LV_ALIGN_TOP_LEFT, 106, 9);
    s_clock = mk_label(scr, "--:--", &lv_font_montserrat_20);
    lv_obj_align(s_clock, LV_ALIGN_TOP_RIGHT, -6, 4);

    s_cat = cat_create(scr);
    lv_obj_align(s_cat, LV_ALIGN_TOP_LEFT, 6, 57);
    lv_obj_add_flag(s_cat, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_cat, cat_cb, LV_EVENT_CLICKED, NULL);
    s_say = mk_label(scr, "", &lv_font_montserrat_12);
    lv_obj_set_style_bg_opa(s_say, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_say, lv_color_hex(0xfff3e0), 0);
    lv_obj_set_style_text_color(s_say, lv_color_hex(0x3a2214), 0);
    lv_obj_set_style_radius(s_say, 8, 0);
    lv_obj_set_style_pad_hor(s_say, 7, 0);
    lv_obj_set_style_pad_ver(s_say, 3, 0);
    lv_obj_align(s_say, LV_ALIGN_TOP_LEFT, 6, 35);
    s_zzz = mk_label(scr, "", &lv_font_montserrat_20);
    lv_obj_set_style_text_color(s_zzz, lv_color_hex(0x9fc9ff), 0);
    lv_obj_align(s_zzz, LV_ALIGN_TOP_LEFT, 122, 66);

    s_arc = lv_arc_create(scr);
    lv_obj_set_size(s_arc, 140, 140);
    lv_obj_align(s_arc, LV_ALIGN_TOP_RIGHT, -6, 48);
    lv_arc_set_rotation(s_arc, 270);
    lv_arc_set_bg_angles(s_arc, 0, 360);
    lv_arc_set_range(s_arc, 0, 1000);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    s_time = mk_label(s_arc, "", &lv_font_montserrat_28);
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, -2);
    s_phase = mk_label(s_arc, "", &lv_font_montserrat_12);
    lv_obj_align(s_phase, LV_ALIGN_CENTER, 0, -28);
    s_dots = mk_label(s_arc, "", &lv_font_montserrat_12);
    lv_obj_align(s_dots, LV_ALIGN_CENTER, 0, 26);

    lv_obj_align(mk_btn(scr, LV_SYMBOL_SETTINGS, 48, 38, set_open_cb, NULL), LV_ALIGN_BOTTOM_LEFT, 4, -3);
    lv_obj_t *b = mk_btn(scr, "", 136, 38, go_cb, NULL);
    lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, 58, -3);
    s_go = lv_obj_get_child(b, 0);
    lv_obj_align(mk_btn(scr, LV_SYMBOL_NEXT, 56, 38, skip_cb, NULL), LV_ALIGN_BOTTOM_RIGHT, -62, -3);
    lv_obj_align(mk_btn(scr, LV_SYMBOL_REFRESH, 52, 38, reset_cb, NULL), LV_ALIGN_BOTTOM_RIGHT, -4, -3);
    refresh();
    clock_refresh();
    lv_timer_create(tick_cb, 100, NULL);
}

void app_main(void)
{
    ESP_ERROR_CHECK(cyd_init("pomo"));
    cfg_load();
    pomo_init(&s_p, &s_cfg.t);
    music_init();
    net_init(cyd_cfg_str("tz", "<+07>-7"), cyd_cfg_str("ntp", "pool.ntp.org"));
    cyd_lock(-1);
    build_ui();
    cyd_unlock();
    if (s_ssid[0]) net_set_wifi(s_ssid, s_pass);
    cyd_link_cfg_t link = {.id = "pomo"}; /* đẩy firmware / về launcher qua USB */
    cyd_link_start(&link);
}
