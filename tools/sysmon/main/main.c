/*
 * sysmon: hiện thông số máy Linux (CPU, nhiệt, RAM, GPU, mạng, đĩa) lên CYD qua cáp USB.
 * PC chạy scripts/sysmon-host.py, gửi mỗi giây một dòng "CYDSYS {json}" trên UART0
 * (docs/sysmon-protocol.md). Dòng đi qua cyd_link (hook cb.line) nên CYDPING/CYDBOOT/CYDPUT
 * vẫn dùng được; PONG trả "PONG sysmon". Chạm màn (ngoài nút) để đổi trang tổng quan / từng nhân.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "cyd.h"
#include "cyd_link.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "sysmon";

#define MAX_CORES 32
#define HIST 60
#define STALE_MS 3000

/* ---- dữ liệu ---- */
typedef struct {
    float cpu, temp;
    int ncores;
    float cores[MAX_CORES];
    float ram[2], swap[2]; /* MB used,total; total=0 -> không có */
    bool has_gpu;
    float gpu_util, gpu_temp, gpu_mem[2];
    bool has_disk, has_net, has_load;
    float disk[2], net[2], load[3];
    char host[32];
    long up;
    int nfans;
    float fans[4], fs[2]; /* rpm; GB used,total */
} sys_t;

static char s_pending[CYD_LINK_LINE_MAX];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_sem;
static volatile int64_t s_last_us = -1;
static unsigned s_count;

static void link_line(const char *line, void *ctx)
{
    if (strncmp(line, "CYDSYS ", 7) != 0) return;
    portENTER_CRITICAL(&s_mux);
    strlcpy(s_pending, line + 7, sizeof s_pending);
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_sem);
}

static float num(const cJSON *o, float def)
{
    return cJSON_IsNumber(o) ? (float)o->valuedouble : def;
}

static int num_arr(const cJSON *a, float *out, int max)
{
    if (!cJSON_IsArray(a)) return 0;
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, a)
    {
        if (n >= max) break;
        out[n++] = num(it, 0);
    }
    return n;
}

static bool parse(const char *js, sys_t *d)
{
    cJSON *r = cJSON_Parse(js);
    if (!r) return false;
    memset(d, 0, sizeof *d);
    d->cpu = num(cJSON_GetObjectItem(r, "cpu"), NAN);
    d->temp = num(cJSON_GetObjectItem(r, "temp"), NAN);
    d->ncores = num_arr(cJSON_GetObjectItem(r, "cores"), d->cores, MAX_CORES);
    num_arr(cJSON_GetObjectItem(r, "ram"), d->ram, 2);
    num_arr(cJSON_GetObjectItem(r, "swap"), d->swap, 2);
    const cJSON *g = cJSON_GetObjectItem(r, "gpu");
    if (cJSON_IsObject(g)) {
        d->has_gpu = true;
        d->gpu_util = num(cJSON_GetObjectItem(g, "util"), NAN);
        d->gpu_temp = num(cJSON_GetObjectItem(g, "temp"), NAN);
        num_arr(cJSON_GetObjectItem(g, "mem"), d->gpu_mem, 2);
    }
    d->has_disk = num_arr(cJSON_GetObjectItem(r, "disk"), d->disk, 2) == 2;
    d->has_net = num_arr(cJSON_GetObjectItem(r, "net"), d->net, 2) == 2;
    d->has_load = num_arr(cJSON_GetObjectItem(r, "load"), d->load, 3) == 3;
    const cJSON *h = cJSON_GetObjectItem(r, "host");
    if (cJSON_IsString(h)) strlcpy(d->host, h->valuestring, sizeof d->host);
    d->up = (long)num(cJSON_GetObjectItem(r, "up"), -1);
    d->nfans = num_arr(cJSON_GetObjectItem(r, "fans"), d->fans, 4);
    num_arr(cJSON_GetObjectItem(r, "fs"), d->fs, 2);
    cJSON_Delete(r);
    return true;
}

/* ---- giao diện ----
 * Đầu (0..29): nút về launcher, tên máy, uptime.  Giữa (30..203): trang.  Dưới (204..239): 3 nút chọn trang. */
#define NPAGE 3
#define PG_Y 30
#define PG_H 174
static lv_obj_t *pg[NPAGE], *tab_btn[NPAGE], *l_host, *l_up, *wait_box;
static lv_obj_t *arc[4], *arc_val[4], *arc_sub[4]; /* CPU, TEMP, RAM, GPU */
static lv_obj_t *chart;
static lv_chart_series_t *ser_cpu, *ser_tmp;
static lv_obj_t *core_bar[MAX_CORES], *core_lbl[MAX_CORES], *l_load;
static int s_ncores_ui;
/* trang Hệ thống: mỗi hàng = tên + giá trị (+ thanh) */
enum { R_NET, R_DISKIO, R_FS, R_SWAP, R_VRAM, R_FAN, R_N };
static lv_obj_t *row_val[R_N], *row_bar[R_N];

#define C_DIM lv_color_hex(0x9e9e9e)
#define C_CARD lv_color_hex(0x161a22)

static lv_color_t level_color(float v, float warn, float crit)
{
    if (isnan(v)) return lv_palette_main(LV_PALETTE_GREY);
    if (v >= crit) return lv_palette_main(LV_PALETTE_RED);
    if (v >= warn) return lv_palette_main(LV_PALETTE_YELLOW);
    return lv_palette_main(LV_PALETTE_GREEN);
}

static lv_obj_t *label(lv_obj_t *p, const lv_font_t *f, int x, int y)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_pos(l, x, y);
    lv_label_set_text(l, "");
    return l;
}

static void show_page(int n)
{
    for (int i = 0; i < NPAGE; i++) {
        if (i == n) {
            lv_obj_clear_flag(pg[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_state(tab_btn[i], LV_STATE_CHECKED);
        } else {
            lv_obj_add_flag(pg[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_state(tab_btn[i], LV_STATE_CHECKED);
        }
    }
}

static void tab_cb(lv_event_t *e) { show_page((int)(intptr_t)lv_event_get_user_data(e)); }

static lv_obj_t *bar(lv_obj_t *p, int x, int y, int w, int h)
{
    lv_obj_t *b = lv_bar_create(p);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_bar_set_range(b, 0, 1000);
    lv_obj_set_style_radius(b, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(b, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x303030), LV_PART_MAIN);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_CLICKABLE);
    return b;
}

/* Thẻ đồng hồ vòng: tên trên, số lớn giữa, dòng phụ dưới. */
static void gauge(lv_obj_t *p, int i, const char *cap)
{
    int x = 2 + i * 79;
    lv_obj_t *card = lv_obj_create(p);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 77, 96);
    lv_obj_set_pos(card, x, 0);
    lv_obj_set_style_bg_color(card, C_CARD, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 6, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *a = arc[i] = lv_arc_create(card);
    lv_obj_set_size(a, 70, 70);
    lv_obj_align(a, LV_ALIGN_TOP_MID, 0, 4);
    lv_arc_set_rotation(a, 135);
    lv_arc_set_bg_angles(a, 0, 270);
    lv_arc_set_range(a, 0, 100);
    lv_arc_set_value(a, 0);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(a, 7, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, 7, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(0x303030), LV_PART_MAIN);
    lv_obj_t *v = arc_val[i] = lv_label_create(a);
    lv_obj_set_style_text_font(v, &lv_font_montserrat_20, 0);
    lv_label_set_text(v, "--");
    lv_obj_align(v, LV_ALIGN_CENTER, 0, -2);
    lv_obj_t *c = lv_label_create(a);
    lv_obj_set_style_text_font(c, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(c, C_DIM, 0);
    lv_label_set_text(c, cap);
    lv_obj_align(c, LV_ALIGN_BOTTOM_MID, 0, 2);
    lv_obj_t *s = arc_sub[i] = lv_label_create(card);
    lv_obj_set_style_text_font(s, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s, C_DIM, 0);
    lv_label_set_text(s, "");
    lv_obj_align(s, LV_ALIGN_BOTTOM_MID, 0, -3);
}

static void gauge_set(int i, float v, float warn, float crit, const char *txt, const char *sub)
{
    if (isnan(v)) {
        lv_arc_set_value(arc[i], 0);
        lv_label_set_text(arc_val[i], "--");
    } else {
        lv_arc_set_value(arc[i], (int)lroundf(v));
        lv_label_set_text(arc_val[i], txt);
    }
    lv_obj_set_style_arc_color(arc[i], level_color(v, warn, crit), LV_PART_INDICATOR);
    lv_label_set_text(arc_sub[i], sub);
}

static lv_obj_t *page_create(lv_obj_t *scr)
{
    lv_obj_t *p = lv_obj_create(scr);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, 320, PG_H);
    lv_obj_set_pos(p, 0, PG_Y);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

static void sys_row(lv_obj_t *p, int r, const char *name, bool with_bar)
{
    int y = 4 + r * 28;
    lv_obj_t *n = label(p, &lv_font_montserrat_14, 8, y + 2);
    lv_obj_set_style_text_color(n, C_DIM, 0);
    lv_label_set_text(n, name);
    row_val[r] = label(p, &lv_font_montserrat_20, 86, y - 2);
    lv_label_set_text(row_val[r], "--");
    row_bar[r] = with_bar ? bar(p, 236, y + 5, 78, 10) : NULL;
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *lb = cyd_launcher_button(scr);
    lv_obj_set_size(lb, 44, 26);
    lv_label_set_text(lv_obj_get_child(lb, 0), LV_SYMBOL_HOME);
    l_host = label(scr, &lv_font_montserrat_20, 54, 3);
    lv_obj_set_width(l_host, 170);
    lv_label_set_long_mode(l_host, LV_LABEL_LONG_DOT);
    l_up = label(scr, &lv_font_montserrat_12, 0, 9);
    lv_obj_set_style_text_color(l_up, C_DIM, 0);
    lv_obj_set_width(l_up, 92);
    lv_obj_set_style_text_align(l_up, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_x(l_up, 224);

    /* trang 0: tổng quan */
    lv_obj_t *p = pg[0] = page_create(scr);
    gauge(p, 0, "CPU %");
    gauge(p, 1, "TEMP C");
    gauge(p, 2, "RAM %");
    gauge(p, 3, "GPU %");
    chart = lv_chart_create(p);
    lv_obj_set_size(chart, 316, 74);
    lv_obj_set_pos(chart, 2, 100);
    lv_obj_clear_flag(chart, LV_OBJ_FLAG_CLICKABLE);
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart, HIST);
    lv_chart_set_update_mode(chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_range(chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_div_line_count(chart, 3, 0);
    lv_obj_set_style_size(chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_line_width(chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(chart, C_CARD, 0);
    lv_obj_set_style_border_width(chart, 0, 0);
    lv_obj_set_style_radius(chart, 6, 0);
    lv_obj_set_style_line_color(chart, lv_color_hex(0x2a2f3a), 0);
    lv_obj_set_style_pad_all(chart, 3, 0);
    ser_cpu = lv_chart_add_series(chart, lv_palette_main(LV_PALETTE_CYAN), LV_CHART_AXIS_PRIMARY_Y);
    ser_tmp = lv_chart_add_series(chart, lv_palette_main(LV_PALETTE_ORANGE), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_value(chart, ser_cpu, LV_CHART_POINT_NONE);
    lv_chart_set_all_value(chart, ser_tmp, LV_CHART_POINT_NONE);
    lv_obj_t *lg = label(chart, &lv_font_montserrat_12, 2, 0);
    lv_label_set_recolor(lg, true);
    lv_label_set_text(lg, "#00bcd4 CPU%#  #ff9800 TEMP C#  60s");

    /* trang 1: từng nhân */
    p = pg[1] = page_create(scr);
    l_load = label(p, &lv_font_montserrat_14, 6, 2);
    lv_obj_set_style_text_color(l_load, C_DIM, 0);

    /* trang 2: hệ thống */
    p = pg[2] = page_create(scr);
    sys_row(p, R_NET, "Net", false);
    sys_row(p, R_DISKIO, "Disk I/O", false);
    sys_row(p, R_FS, "Disk /", true);
    sys_row(p, R_SWAP, "Swap", true);
    sys_row(p, R_VRAM, "VRAM", true);
    sys_row(p, R_FAN, "Fan", false);

    /* thanh nút chọn trang */
    static const char *names[NPAGE] = {LV_SYMBOL_HOME " Overview", "CPU", LV_SYMBOL_DRIVE " System"};
    for (int i = 0; i < NPAGE; i++) {
        lv_obj_t *b = tab_btn[i] = lv_btn_create(scr);
        lv_obj_set_size(b, 102, 32);
        lv_obj_set_pos(b, 4 + i * 105, 206);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x263040), 0);
        lv_obj_set_style_bg_color(b, lv_palette_main(LV_PALETTE_BLUE), LV_STATE_CHECKED);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, names[i]);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, tab_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    show_page(0);

    wait_box = lv_label_create(scr);
    lv_obj_set_style_text_font(wait_box, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_align(wait_box, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(wait_box, lv_color_hex(0x202040), 0);
    lv_obj_set_style_bg_opa(wait_box, LV_OPA_90, 0);
    lv_obj_set_style_pad_all(wait_box, 12, 0);
    lv_obj_set_style_radius(wait_box, 8, 0);
    lv_obj_set_width(wait_box, 290);
    lv_label_set_long_mode(wait_box, LV_LABEL_LONG_WRAP);
    lv_label_set_text(wait_box, "Waiting for PC\n#aaaaaa plug USB / run sysmon-host.py#");
    lv_label_set_recolor(wait_box, true);
    lv_obj_align(wait_box, LV_ALIGN_CENTER, 0, 0);
}

static void cores_layout(int n)
{
    for (int i = 0; i < s_ncores_ui; i++) {
        lv_obj_del(core_bar[i]);
        lv_obj_del(core_lbl[i]);
    }
    s_ncores_ui = n;
    if (!n) return;
    int w = 312 / n, bw = w > 4 ? w - 3 : w;
    for (int i = 0; i < n; i++) {
        lv_obj_t *b = core_bar[i] = bar(pg[1], 4 + i * w, 22, bw, 132);
        lv_bar_set_range(b, 0, 100);
        lv_obj_t *l = core_lbl[i] = lv_label_create(pg[1]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
        lv_obj_set_width(l, w);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(l, 4 + i * w - 1, 157);
        lv_label_set_text(l, "");
        if (n > 16 && (i & 1)) lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    }
}

static void fmt_rate(char *b, size_t n, float kbs)
{
    if (kbs >= 1000) snprintf(b, n, "%.1fM", kbs / 1024);
    else snprintf(b, n, "%.0fK", kbs);
}

static void row_set(int r, const char *txt, float frac)
{
    lv_label_set_text(row_val[r], txt);
    if (!row_bar[r]) return;
    if (frac < 0) {
        lv_bar_set_value(row_bar[r], 0, LV_ANIM_OFF);
        return;
    }
    lv_bar_set_value(row_bar[r], (int)(frac * 1000), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(row_bar[r], level_color(frac * 100, 75, 90), LV_PART_INDICATOR);
}

static void ui_update(const sys_t *d)
{
    char b[64], s[24], x[12], y[12];
    lv_label_set_text(l_host, d->host[0] ? d->host : "PC");
    if (d->up >= 86400) lv_label_set_text_fmt(l_up, "up %ldd %02ldh", d->up / 86400, d->up / 3600 % 24);
    else if (d->up >= 0) lv_label_set_text_fmt(l_up, "up %ldh %02ldm", d->up / 3600, d->up / 60 % 60);

    snprintf(b, sizeof b, "%.0f", d->cpu);
    if (d->has_load) snprintf(s, sizeof s, "load %.1f", d->load[0]);
    else s[0] = 0;
    gauge_set(0, d->cpu, 60, 85, b, s);
    snprintf(b, sizeof b, "%.0f", d->temp);
    gauge_set(1, d->temp, 65, 80, b, "");
    float rp = d->ram[1] > 0 ? d->ram[0] * 100 / d->ram[1] : NAN;
    snprintf(b, sizeof b, "%.0f", rp);
    snprintf(s, sizeof s, d->ram[1] > 0 ? "%.1f/%.0fG" : "", d->ram[0] / 1024, d->ram[1] / 1024);
    gauge_set(2, rp, 75, 90, b, s);
    float gu = d->has_gpu ? d->gpu_util : NAN;
    snprintf(b, sizeof b, "%.0f", gu);
    s[0] = 0;
    if (d->has_gpu && !isnan(d->gpu_temp)) snprintf(s, sizeof s, "%.0f C", d->gpu_temp);
    gauge_set(3, gu, 60, 85, b, d->has_gpu ? s : "n/a");

    lv_chart_set_next_value(chart, ser_cpu, isnan(d->cpu) ? LV_CHART_POINT_NONE : (lv_coord_t)lroundf(d->cpu));
    lv_chart_set_next_value(chart, ser_tmp, isnan(d->temp) ? LV_CHART_POINT_NONE : (lv_coord_t)lroundf(d->temp));

    if (d->has_load)
        lv_label_set_text_fmt(l_load, "%d cores   load %.2f %.2f %.2f", d->ncores, d->load[0], d->load[1], d->load[2]);
    if (d->ncores != s_ncores_ui) cores_layout(d->ncores);
    for (int i = 0; i < d->ncores; i++) {
        lv_bar_set_value(core_bar[i], (int)lroundf(d->cores[i]), LV_ANIM_OFF);
        lv_obj_set_style_bg_color(core_bar[i], level_color(d->cores[i], 60, 85), LV_PART_INDICATOR);
        lv_label_set_text_fmt(core_lbl[i], "%.0f", d->cores[i]);
    }

    if (d->has_net) {
        fmt_rate(x, sizeof x, d->net[0]);
        fmt_rate(y, sizeof y, d->net[1]);
        snprintf(b, sizeof b, LV_SYMBOL_DOWN " %s  " LV_SYMBOL_UP " %s", x, y);
        row_set(R_NET, b, -1);
    }
    if (d->has_disk) {
        fmt_rate(x, sizeof x, d->disk[0]);
        fmt_rate(y, sizeof y, d->disk[1]);
        snprintf(b, sizeof b, "R %s  W %s", x, y);
        row_set(R_DISKIO, b, -1);
    }
    if (d->fs[1] > 0) {
        snprintf(b, sizeof b, "%.0f/%.0f G", d->fs[0], d->fs[1]);
        row_set(R_FS, b, d->fs[0] / d->fs[1]);
    } else row_set(R_FS, "--", -1);
    if (d->swap[1] > 0) {
        snprintf(b, sizeof b, "%.1f/%.0f G", d->swap[0] / 1024, d->swap[1] / 1024);
        row_set(R_SWAP, b, d->swap[0] / d->swap[1]);
    } else row_set(R_SWAP, "--", -1);
    if (d->has_gpu && d->gpu_mem[1] > 0) {
        snprintf(b, sizeof b, "%.1f/%.0f G", d->gpu_mem[0] / 1024, d->gpu_mem[1] / 1024);
        row_set(R_VRAM, b, d->gpu_mem[0] / d->gpu_mem[1]);
    } else row_set(R_VRAM, "--", -1);
    if (d->nfans) {
        int k = 0;
        b[0] = 0;
        for (int i = 0; i < d->nfans && k < (int)sizeof b; i++) k += snprintf(b + k, sizeof b - k, "%s%.0f", i ? " / " : "", d->fans[i]);
        if (k < (int)sizeof b) snprintf(b + k, sizeof b - k, " rpm");
        row_set(R_FAN, b, -1);
    } else row_set(R_FAN, "n/a", -1);
}

static void stale_timer(lv_timer_t *t)
{
    int64_t last = s_last_us;
    bool stale = last < 0 || esp_timer_get_time() - last > STALE_MS * 1000LL;
    if (stale == lv_obj_has_flag(wait_box, LV_OBJ_FLAG_HIDDEN)) {
        if (stale) lv_obj_clear_flag(wait_box, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(wait_box, LV_OBJ_FLAG_HIDDEN);
    }
}

static void heap_log(const char *what)
{
    ESP_LOGI(TAG, "%s: heap free %u min %u largest %u, %u updates", what, heap_caps_get_free_size(MALLOC_CAP_8BIT),
             heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT), heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
             s_count);
    cyd_log_printf("%s: heap free %u, %u updates\n", what, heap_caps_get_free_size(MALLOC_CAP_8BIT), s_count);
}

/* Parse JSON ngoài task link (task link chỉ chép dòng) rồi vẽ dưới khoá LVGL. */
static void parse_task(void *arg)
{
    static char js[CYD_LINK_LINE_MAX];
    static sys_t d;
    int64_t next_log = esp_timer_get_time() + 30000000LL;
    for (;;) {
        bool got = xSemaphoreTake(s_sem, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (got) {
            portENTER_CRITICAL(&s_mux);
            strlcpy(js, s_pending, sizeof js);
            portEXIT_CRITICAL(&s_mux);
            if (parse(js, &d)) {
                s_last_us = esp_timer_get_time();
                s_count++;
                cyd_lock(-1);
                ui_update(&d);
                cyd_unlock();
            } else ESP_LOGW(TAG, "bad json (%u B)", (unsigned)strlen(js));
        }
        if (esp_timer_get_time() >= next_log) {
            next_log += 30000000LL;
            heap_log("periodic");
        }
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(cyd_init("sysmon"));
    s_sem = xSemaphoreCreateBinary();
    cyd_lock(-1);
    build_ui();
    lv_timer_create(stale_timer, 500, NULL);
    cyd_unlock();
    xTaskCreate(parse_task, "sysparse", 4096, NULL, 4, NULL);
    ESP_ERROR_CHECK(cyd_link_start(&(cyd_link_cfg_t){.id = "sysmon", .line = link_line}));
    heap_log("after init");
}
