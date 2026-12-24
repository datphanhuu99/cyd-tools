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

/* ---- giao diện ---- */
static lv_obj_t *pg[2], *l_host, *l_load, *wait_box;
static lv_obj_t *arc_cpu, *arc_tmp, *l_cpu, *l_tmp;
static lv_obj_t *l_extra, *l_ram, *bar_ram, *l_swap, *l_gpu, *l_net, *l_disk;
static lv_obj_t *chart;
static lv_chart_series_t *ser_cpu, *ser_tmp;
static lv_obj_t *core_bar[MAX_CORES], *core_lbl[MAX_CORES], *l_cores_title;
static int s_ncores_ui;
static int s_page;

static lv_color_t level_color(float v, float warn, float crit)
{
    if (isnan(v)) return lv_palette_main(LV_PALETTE_GREY);
    if (v >= crit) return lv_palette_main(LV_PALETTE_RED);
    if (v >= warn) return lv_palette_main(LV_PALETTE_YELLOW);
    return lv_palette_main(LV_PALETTE_GREEN);
}

static void page_click(lv_event_t *e)
{
    lv_obj_add_flag(pg[s_page], LV_OBJ_FLAG_HIDDEN);
    s_page ^= 1;
    lv_obj_clear_flag(pg[s_page], LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *label(lv_obj_t *p, const lv_font_t *f, int x, int y)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_pos(l, x, y);
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t *gauge(lv_obj_t *p, int x, const char *cap, lv_obj_t **val, int lo, int hi)
{
    lv_obj_t *a = lv_arc_create(p);
    lv_obj_set_size(a, 98, 98);
    lv_obj_set_pos(a, x, 2);
    lv_arc_set_rotation(a, 135);
    lv_arc_set_bg_angles(a, 0, 270);
    lv_arc_set_range(a, lo, hi);
    lv_arc_set_value(a, lo);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(a, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(0x303030), LV_PART_MAIN);
    *val = lv_label_create(a);
    lv_obj_set_style_text_font(*val, &lv_font_montserrat_28, 0);
    lv_label_set_text(*val, "--");
    lv_obj_align(*val, LV_ALIGN_CENTER, 0, -4);
    lv_obj_t *c = lv_label_create(a);
    lv_obj_set_style_text_font(c, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(c, lv_palette_lighten(LV_PALETTE_GREY, 1), 0);
    lv_label_set_text(c, cap);
    lv_obj_align(c, LV_ALIGN_BOTTOM_MID, 0, 0);
    return a;
}

static lv_obj_t *page_create(lv_obj_t *scr)
{
    lv_obj_t *p = lv_obj_create(scr);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, 320, 208);
    lv_obj_set_pos(p, 0, 32);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(p, page_click, LV_EVENT_CLICKED, NULL);
    return p;
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    cyd_launcher_button(scr);
    l_host = label(scr, &lv_font_montserrat_14, 104, 1);
    lv_obj_set_width(l_host, 214);
    lv_label_set_long_mode(l_host, LV_LABEL_LONG_CLIP);
    l_load = label(scr, &lv_font_montserrat_12, 104, 17);
    lv_obj_set_style_text_color(l_load, lv_palette_lighten(LV_PALETTE_GREY, 1), 0);

    /* trang 0: tổng quan */
    lv_obj_t *p = pg[0] = page_create(scr);
    arc_cpu = gauge(p, 2, "CPU %", &l_cpu, 0, 100);
    arc_tmp = gauge(p, 102, "TEMP C", &l_tmp, 20, 100);
    l_ram = label(p, &lv_font_montserrat_14, 206, 2);
    bar_ram = lv_bar_create(p);
    lv_obj_set_size(bar_ram, 110, 12);
    lv_obj_set_pos(bar_ram, 206, 21);
    lv_bar_set_range(bar_ram, 0, 1000);
    lv_obj_set_style_bg_color(bar_ram, lv_color_hex(0x303030), LV_PART_MAIN);
    lv_obj_clear_flag(bar_ram, LV_OBJ_FLAG_CLICKABLE);
    l_swap = label(p, &lv_font_montserrat_12, 206, 36);
    l_gpu = label(p, &lv_font_montserrat_14, 206, 52);
    l_net = label(p, &lv_font_montserrat_14, 206, 70);
    l_disk = label(p, &lv_font_montserrat_14, 206, 88);

    chart = lv_chart_create(p);
    lv_obj_set_size(chart, 312, 98);
    lv_obj_set_pos(chart, 4, 108);
    lv_obj_clear_flag(chart, LV_OBJ_FLAG_CLICKABLE);
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart, HIST);
    lv_chart_set_update_mode(chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_range(chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_div_line_count(chart, 5, 0);
    lv_obj_set_style_size(chart, 0, LV_PART_INDICATOR); /* không vẽ điểm */
    lv_obj_set_style_line_width(chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(chart, lv_color_hex(0x101010), 0);
    lv_obj_set_style_border_color(chart, lv_color_hex(0x303030), 0);
    lv_obj_set_style_line_color(chart, lv_color_hex(0x282828), 0);
    lv_obj_set_style_pad_all(chart, 2, 0);
    ser_cpu = lv_chart_add_series(chart, lv_palette_main(LV_PALETTE_CYAN), LV_CHART_AXIS_PRIMARY_Y);
    ser_tmp = lv_chart_add_series(chart, lv_palette_main(LV_PALETTE_ORANGE), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_value(chart, ser_cpu, LV_CHART_POINT_NONE);
    lv_chart_set_all_value(chart, ser_tmp, LV_CHART_POINT_NONE);
    lv_obj_t *lg = label(chart, &lv_font_montserrat_12, 2, 0);
    lv_label_set_recolor(lg, true);
    lv_label_set_text(lg, "#00bcd4 CPU%#  #ff9800 TEMP C#  60s");

    /* trang 1: từng nhân */
    p = pg[1] = page_create(scr);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    l_cores_title = label(p, &lv_font_montserrat_14, 4, 0);
    lv_label_set_text(l_cores_title, "Per-core (tap to go back)");
    l_extra = label(p, &lv_font_montserrat_14, 4, 186);
    lv_obj_set_width(l_extra, 312);
    lv_label_set_long_mode(l_extra, LV_LABEL_LONG_CLIP);

    wait_box = lv_label_create(scr);
    lv_obj_set_style_text_font(wait_box, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_align(wait_box, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(wait_box, lv_color_hex(0x202040), 0);
    lv_obj_set_style_bg_opa(wait_box, LV_OPA_90, 0);
    lv_obj_set_style_pad_all(wait_box, 12, 0);
    lv_obj_set_style_radius(wait_box, 8, 0);
    lv_obj_set_width(wait_box, 290);
    lv_label_set_long_mode(wait_box, LV_LABEL_LONG_WRAP);
    lv_label_set_text(wait_box, "Waiting for PC\n#aaaaaa run scripts/sysmon-host.py#");
    lv_label_set_recolor(wait_box, true);
    lv_obj_align(wait_box, LV_ALIGN_CENTER, 0, 16);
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
        lv_obj_t *b = core_bar[i] = lv_bar_create(pg[1]);
        lv_obj_set_size(b, bw, 144);
        lv_obj_set_pos(b, 4 + i * w, 20);
        lv_bar_set_range(b, 0, 100);
        lv_obj_set_style_radius(b, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(b, 2, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x303030), LV_PART_MAIN);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *l = core_lbl[i] = lv_label_create(pg[1]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
        lv_obj_set_width(l, w);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(l, 4 + i * w - 1, 167);
        lv_label_set_text(l, "");
        if (n > 16 && (i & 1)) lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN); /* hẹp quá: nhãn xen kẽ */
    }
}

static void fmt_rate(char *b, size_t n, float kbs)
{
    if (kbs >= 1000) snprintf(b, n, "%.1fM", kbs / 1024);
    else snprintf(b, n, "%.0fK", kbs);
}

static void ui_update(const sys_t *d)
{
    char b[64], x[12], y[12];
    if (d->host[0] || d->up >= 0) {
        char u[24] = "";
        if (d->up >= 86400) snprintf(u, sizeof u, "up %ldd %02ldh", d->up / 86400, d->up / 3600 % 24);
        else if (d->up >= 0) snprintf(u, sizeof u, "up %ldh %02ldm", d->up / 3600, d->up / 60 % 60);
        snprintf(b, sizeof b, "%s  %s", d->host, u);
        lv_label_set_text(l_host, b);
    }
    if (d->has_load) lv_label_set_text_fmt(l_load, "load %.2f %.2f %.2f", d->load[0], d->load[1], d->load[2]);

    if (!isnan(d->cpu)) {
        lv_arc_set_value(arc_cpu, (int)lroundf(d->cpu));
        lv_label_set_text_fmt(l_cpu, "%.0f", d->cpu);
    } else lv_label_set_text(l_cpu, "--");
    lv_obj_set_style_arc_color(arc_cpu, level_color(d->cpu, 60, 85), LV_PART_INDICATOR);
    if (!isnan(d->temp)) {
        lv_arc_set_value(arc_tmp, (int)lroundf(d->temp));
        lv_label_set_text_fmt(l_tmp, "%.0f", d->temp);
    } else lv_label_set_text(l_tmp, "--");
    lv_obj_set_style_arc_color(arc_tmp, level_color(d->temp, 65, 80), LV_PART_INDICATOR);

    if (d->ram[1] > 0) {
        lv_label_set_text_fmt(l_ram, "RAM %.1f/%.0fG", d->ram[0] / 1024, d->ram[1] / 1024);
        float f = d->ram[0] / d->ram[1];
        lv_bar_set_value(bar_ram, (int)(f * 1000), LV_ANIM_OFF);
        lv_obj_set_style_bg_color(bar_ram, level_color(f * 100, 75, 90), LV_PART_INDICATOR);
    }
    if (d->swap[1] > 0) lv_label_set_text_fmt(l_swap, "swap %.1f/%.0fG", d->swap[0] / 1024, d->swap[1] / 1024);
    else lv_label_set_text(l_swap, "");
    if (d->has_gpu) {
        char t[12] = "", u[8] = "--";
        if (!isnan(d->gpu_util)) snprintf(u, sizeof u, "%.0f%%", d->gpu_util);
        if (!isnan(d->gpu_temp)) snprintf(t, sizeof t, " %.0fC", d->gpu_temp);
        lv_label_set_text_fmt(l_gpu, "GPU %s%s", u, t);
    } else lv_label_set_text(l_gpu, "");
    if (d->has_net) {
        fmt_rate(x, sizeof x, d->net[0]);
        fmt_rate(y, sizeof y, d->net[1]);
        lv_label_set_text_fmt(l_net, LV_SYMBOL_DOWN "%s " LV_SYMBOL_UP "%s", x, y);
    }
    if (d->has_disk) {
        fmt_rate(x, sizeof x, d->disk[0]);
        fmt_rate(y, sizeof y, d->disk[1]);
        lv_label_set_text_fmt(l_disk, "R%s W%s", x, y);
    }
    lv_chart_set_next_value(chart, ser_cpu, isnan(d->cpu) ? LV_CHART_POINT_NONE : (lv_coord_t)lroundf(d->cpu));
    lv_chart_set_next_value(chart, ser_tmp, isnan(d->temp) ? LV_CHART_POINT_NONE : (lv_coord_t)lroundf(d->temp));

    {
        char e[96] = "";
        int k = 0;
        if (d->fs[1] > 0) k += snprintf(e + k, sizeof e - k, "Disk / %.0f/%.0fG  ", d->fs[0], d->fs[1]);
        if (d->has_gpu && d->gpu_mem[1] > 0 && k < (int)sizeof e)
            k += snprintf(e + k, sizeof e - k, "VRAM %.1f/%.0fG  ", d->gpu_mem[0] / 1024, d->gpu_mem[1] / 1024);
        if (d->nfans && k < (int)sizeof e) {
            k += snprintf(e + k, sizeof e - k, "Fan");
            for (int i = 0; i < d->nfans && k < (int)sizeof e; i++) k += snprintf(e + k, sizeof e - k, " %.0f", d->fans[i]);
        }
        lv_label_set_text(l_extra, e);
    }
    if (d->ncores != s_ncores_ui) cores_layout(d->ncores);
    for (int i = 0; i < d->ncores; i++) {
        lv_bar_set_value(core_bar[i], (int)lroundf(d->cores[i]), LV_ANIM_OFF);
        lv_obj_set_style_bg_color(core_bar[i], level_color(d->cores[i], 60, 85), LV_PART_INDICATOR);
        lv_label_set_text_fmt(core_lbl[i], "%.0f", d->cores[i]);
    }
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
