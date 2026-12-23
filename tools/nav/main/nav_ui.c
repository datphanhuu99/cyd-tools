/* nav_ui: bản đồ heading-up vẽ thẳng vào buffer từng phần của LVGL (LV_EVENT_DRAW_MAIN, không canvas). */
#include <math.h>
#include <stdio.h>
#include "cyd.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nav.h"

static const char *TAG = "navui";

#define BAR_H 56
#define MARK_X 160
#define MARK_Y 175
#define PX_RADIUS (MARK_Y - BAR_H) /* radius mét = từ marker tới mép trên vùng bản đồ */
#define FRAME_MS 70                /* ~14 fps tối đa */

static const uint16_t ZOOMS[3] = {100, 200, 500};
static int s_zi = 1;
static volatile uint32_t s_dirty;
static lv_obj_t *s_map, *s_icon, *s_dist, *s_name, *s_remain, *s_wait, *s_ble, *s_speed, *s_zbtn[3];
static uint32_t s_frames, s_draw_us;

/* lớp đường 0..6: độ dày, màu (nền tối, đọc được ngoài trời) */
static const uint8_t CLS_W[7] = {7, 6, 5, 4, 3, 2, 1};
static const uint32_t CLS_C[7] = {0xF2F2F2, 0xDCDCDC, 0xC4C4C4, 0xAAAAAA, 0x8E8E8E, 0x646C74, 0x4C5864};
#define BG_COLOR 0x0E1216
#define ROUTE_COLOR 0x00D0FF

void nav_ui_mark(uint32_t bits) { __atomic_fetch_or(&s_dirty, bits, __ATOMIC_RELAXED); }
uint16_t nav_ui_zoom(void) { return ZOOMS[s_zi]; }

/* ---------- vẽ bản đồ ---------- */
typedef struct {
    float ox, oy, c, s, k; /* gốc (dm, hệ anchor bản đồ), cos/sin heading, px/dm */
    float cx, cy;          /* marker trên màn (toạ độ tuyệt đối) */
    float x0, y0, x1, y1;  /* vùng clip mở rộng */
    float rw;              /* bán kính (dm, hệ bản đồ) phủ hết vùng clip: lọc nhanh trước khi xoay */
} xf_t;

static inline int outcode(const xf_t *t, float x, float y)
{
    float dx = x - t->ox, dy = y - t->oy;
    return (dx < -t->rw) | (dx > t->rw) << 1 | (dy < -t->rw) << 2 | (dy > t->rw) << 3;
}

static inline void xf(const xf_t *t, float x, float y, float *sx, float *sy)
{
    float dx = x - t->ox, dy = y - t->oy;
    *sx = t->cx + (dx * t->c - dy * t->s) * t->k;
    *sy = t->cy - (dx * t->s + dy * t->c) * t->k;
}

/* Liang-Barsky: cắt đoạn vào khung clip. false nếu nằm ngoài hẳn. */
static bool clip(const xf_t *t, float *ax, float *ay, float *bx, float *by)
{
    float dx = *bx - *ax, dy = *by - *ay, u0 = 0, u1 = 1;
    float p[4] = {-dx, dx, -dy, dy};
    float q[4] = {*ax - t->x0, t->x1 - *ax, *ay - t->y0, t->y1 - *ay};
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0) {
            if (q[i] < 0) return false;
        } else {
            float r = q[i] / p[i];
            if (p[i] < 0) {
                if (r > u1) return false;
                if (r > u0) u0 = r;
            } else {
                if (r < u0) return false;
                if (r < u1) u1 = r;
            }
        }
    }
    float x = *ax, y = *ay;
    *ax = x + u0 * dx;
    *ay = y + u0 * dy;
    *bx = x + u1 * dx;
    *by = y + u1 * dy;
    return true;
}

static void polyline(lv_draw_ctx_t *dc, const xf_t *t, const lv_draw_line_dsc_t *d, const nav_pt_t *p, int n,
                     float offx, float offy)
{
    float px = 0, py = 0;
    bool have = false; /* px,py = p[i-1] đã đổi sang màn */
    int pc = outcode(t, p[0].x + offx, p[0].y + offy);
    for (int i = 1; i < n; i++) {
        float wx = p[i].x + offx, wy = p[i].y + offy;
        int qc = outcode(t, wx, wy);
        if (pc & qc) { /* cả đoạn ngoài vùng nhìn thấy */
            pc = qc;
            have = false;
            continue;
        }
        if (!have) xf(t, p[i - 1].x + offx, p[i - 1].y + offy, &px, &py);
        float qx, qy;
        xf(t, wx, wy, &qx, &qy);
        float ax = px, ay = py, bx = qx, by = qy;
        if (clip(t, &ax, &ay, &bx, &by)) {
            lv_point_t a = {(lv_coord_t)lroundf(ax), (lv_coord_t)lroundf(ay)};
            lv_point_t b = {(lv_coord_t)lroundf(bx), (lv_coord_t)lroundf(by)};
            lv_draw_line(dc, d, &a, &b);
        }
        px = qx;
        py = qy;
        pc = qc;
        have = true;
    }
}

static void tri(lv_draw_ctx_t *dc, const lv_draw_rect_dsc_t *d, lv_point_t a, lv_point_t b, lv_point_t c)
{
    lv_point_t p[3] = {a, b, c};
    lv_draw_polygon(dc, d, p, 3);
}

static void draw_marker(lv_draw_ctx_t *dc, int cx, int cy, bool ok)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    /* mũi tên luôn chỉ lên (heading-up): viền trắng, ruột cam; 2 tam giác lồi */
    for (int pass = 0; pass < 2; pass++) {
        int g = pass ? 0 : 3;
        d.bg_color = pass ? lv_color_hex(ok ? 0xFF8C00 : 0x808080) : lv_color_white();
        lv_point_t tip = {cx, cy - 13 - g}, l = {cx - 10 - g, cy + 10 + g}, r = {cx + 10 + g, cy + 10 + g},
                   m = {cx, cy + 4 + (pass ? 0 : 1)};
        tri(dc, &d, tip, r, m);
        tri(dc, &d, tip, m, l);
    }
}

static void map_draw_cb(lv_event_t *e)
{
    lv_draw_ctx_t *dc = lv_event_get_draw_ctx(e);
    int64_t t0 = esp_timer_get_time();
    lv_area_t oa;
    lv_obj_get_coords(s_map, &oa);
    const nav_map_t *m = &g_nav.map;
    const nav_route_t *r = &g_nav.route;

    xf_t t;
    float h = g_nav.pos_ok ? g_nav.heading * (float)M_PI / 1800.0f : 0;
    t.c = cosf(h);
    t.s = sinf(h);
    t.k = (float)PX_RADIUS / (nav_ui_zoom() * 10.0f);
    t.cx = oa.x1 + MARK_X;
    t.cy = oa.y1 + MARK_Y;
    t.x0 = dc->clip_area->x1 - 8;
    t.y0 = dc->clip_area->y1 - 8;
    t.x1 = dc->clip_area->x2 + 8;
    t.y1 = dc->clip_area->y2 + 8;
    {
        float fx = fmaxf(fabsf(t.x0 - t.cx), fabsf(t.x1 - t.cx)), fy = fmaxf(fabsf(t.y0 - t.cy), fabsf(t.y1 - t.cy));
        t.rw = sqrtf(fx * fx + fy * fy) / t.k;
    }
    t.ox = t.oy = 0;
    bool pos_ok = false;
    if (g_nav.pos_ok && m->valid) {
        float dx, dy;
        if (nav_anchor_offset(g_nav.pos_anchor, m->anchor, &dx, &dy)) {
            t.ox = g_nav.pos_x + dx;
            t.oy = g_nav.pos_y + dy;
            pos_ok = true;
        }
    } else if (g_nav.pos_ok) {
        t.ox = g_nav.pos_x;
        t.oy = g_nav.pos_y;
        pos_ok = true;
    }

    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.round_start = d.round_end = 1;
    float wk = nav_ui_zoom() >= 500 ? 0.6f : 1.0f;
    if (m->valid)
        for (int cls = 6; cls >= 0; cls--) { /* lớp nhỏ trước, đường lớn đè lên */
            d.color = lv_color_hex(CLS_C[cls]);
            d.width = CLS_W[cls] * wk < 1 ? 1 : (lv_coord_t)(CLS_W[cls] * wk + 0.5f);
            d.round_start = d.round_end = d.width >= 4; /* đầu tròn tốn, chỉ cho đường to (che khớp nối) */
            for (int i = 0; i < m->nways; i++)
                if (m->ways[i].cls == cls) polyline(dc, &t, &d, &m->pts[m->ways[i].start], m->ways[i].n, 0, 0);
        }
    if (r->n >= 2) {
        float dx = 0, dy = 0;
        bool ok = m->valid ? nav_anchor_offset(r->anchor, m->anchor, &dx, &dy) : true;
        if (ok) {
            d.color = lv_color_hex(ROUTE_COLOR);
            d.width = 7;
            d.round_start = d.round_end = 1;
            polyline(dc, &t, &d, r->pts, r->n, dx, dy);
        }
    }
    draw_marker(dc, t.cx, t.cy, pos_ok);
    s_draw_us += esp_timer_get_time() - t0;
}

/* ---------- biểu tượng rẽ ---------- */
static void seg(lv_draw_ctx_t *dc, lv_draw_line_dsc_t *d, float ax, float ay, float bx, float by)
{
    lv_point_t a = {lroundf(ax), lroundf(ay)}, b = {lroundf(bx), lroundf(by)};
    lv_draw_line(dc, d, &a, &b);
}

/* mũi tên từ (x,y) hướng a (độ, 0 = lên, + = phải) dài len, có đầu */
static void arrow(lv_draw_ctx_t *dc, lv_draw_line_dsc_t *d, float x, float y, float a, float len)
{
    float r = a * (float)M_PI / 180.0f;
    float ex = x + len * sinf(r), ey = y - len * cosf(r);
    seg(dc, d, x, y, ex, ey);
    for (int s = -1; s <= 1; s += 2) {
        float b = r + (float)M_PI + s * 0.6f;
        seg(dc, d, ex, ey, ex + 11 * sinf(b), ey - 11 * cosf(b));
    }
}

static void icon_draw_cb(lv_event_t *e)
{
    lv_draw_ctx_t *dc = lv_event_get_draw_ctx(e);
    if (!g_nav.man_ok) return;
    lv_area_t a;
    lv_obj_get_coords(s_icon, &a);
    float cx = (a.x1 + a.x2) / 2.0f, cy = (a.y1 + a.y2) / 2.0f + 2, bot = a.y2 - 2;
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_white();
    d.width = 5;
    d.round_start = d.round_end = 1;
    static const int16_t ANG[] = {0, -45, -90, -135, 45, 90, 135};
    uint8_t k = g_nav.kind;
    if (k <= 6) {
        if (k == 0) {
            arrow(dc, &d, cx, bot, 0, bot - a.y1 - 4);
        } else {
            seg(dc, &d, cx, bot, cx, cy);
            arrow(dc, &d, cx, cy, ANG[k], 17);
        }
    } else if (k == 7) { /* quay đầu */
        seg(dc, &d, cx + 8, bot, cx + 8, a.y1 + 12);
        seg(dc, &d, cx + 8, a.y1 + 12, cx - 8, a.y1 + 12);
        arrow(dc, &d, cx - 8, a.y1 + 12, 180, 20);
    } else if (k == 8) { /* vòng xuyến */
        lv_draw_arc_dsc_t ad;
        lv_draw_arc_dsc_init(&ad);
        ad.color = lv_color_white();
        ad.width = 4;
        lv_point_t c = {lroundf(cx), lroundf(cy - 4)};
        lv_draw_arc(dc, &ad, &c, 10, 0, 360);
        seg(dc, &d, cx, bot, cx, cy + 6);
        arrow(dc, &d, cx + 7, cy - 11, 45, 10);
    } else if (k == 10) { /* tới nơi: chấm tròn */
        lv_draw_rect_dsc_t rd;
        lv_draw_rect_dsc_init(&rd);
        rd.bg_color = lv_color_hex(0x30D050);
        rd.radius = LV_RADIUS_CIRCLE;
        lv_area_t c = {cx - 12, cy - 12, cx + 12, cy + 12};
        lv_draw_rect(dc, &rd, &c);
    } else { /* 9 nhập làn, 11 xuất phát */
        arrow(dc, &d, cx, bot, 0, bot - a.y1 - 4);
    }
}

/* ---------- chữ ---------- */
static void fmt_dist(char *b, int n, uint32_t m)
{
    if (m < 1000) snprintf(b, n, "%u m", (unsigned)(m >= 100 ? m / 10 * 10 : m));
    else if (m < 10000) snprintf(b, n, "%u.%u km", (unsigned)(m / 1000), (unsigned)(m % 1000 / 100));
    else snprintf(b, n, "%u km", (unsigned)(m / 1000));
}

static void update_text(void)
{
    char b[48], r[16];
    if (!g_nav.man_ok) {
        lv_label_set_text(s_dist, "--");
        lv_label_set_text(s_name, g_nav.map.valid ? "No route" : "No map");
        lv_label_set_text(s_remain, "");
    } else {
        fmt_dist(b, sizeof b, g_nav.dist);
        lv_label_set_text(s_dist, b);
        lv_label_set_text(s_name, g_nav.name[0] ? g_nav.name : "");
        fmt_dist(r, sizeof r, g_nav.remain);
        unsigned min = (g_nav.eta + 59) / 60;
        if (min >= 60) snprintf(b, sizeof b, "%s\n%uh%02u", r, min / 60, min % 60);
        else snprintf(b, sizeof b, "%s\n%u min", r, min);
        lv_label_set_text(s_remain, b);
    }
    lv_obj_invalidate(s_icon);
}

static void update_status(void)
{
    static int last = -1;
    int st = nav_demo_on() ? 9 : nav_ble_state();
    if (st != last) {
        last = st;
        static const char *TXT[] = {"BLE off", "BLE: waiting", "BLE: connected", "BLE: OK"};
        lv_label_set_text(s_ble, st == 9 ? "DEMO" : TXT[st]);
        lv_obj_set_style_text_color(s_ble, lv_color_hex(st >= NAV_BLE_READY ? 0x30D050 : 0xC0A040), 0);
        if (st >= NAV_BLE_CONN) lv_obj_add_flag(s_wait, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(s_wait, LV_OBJ_FLAG_HIDDEN);
    }
}

static void tick_cb(lv_timer_t *tm)
{
    uint32_t d = __atomic_exchange_n(&s_dirty, 0, __ATOMIC_RELAXED);
    if (d & (NAV_DIRTY_MAP | NAV_DIRTY_POS)) {
        lv_obj_invalidate(s_map);
        s_frames++;
    }
    if (d & NAV_DIRTY_POS) {
        char b[16];
        snprintf(b, sizeof b, "%u km/h", (unsigned)((g_nav.speed * 36 + 500) / 1000));
        lv_label_set_text(s_speed, b);
    }
    if (d & (NAV_DIRTY_MAN | NAV_DIRTY_MAP)) update_text();
    update_status();

    static int64_t last;
    int64_t now = esp_timer_get_time();
    if (now - last > 10000000) {
        last = now;
        unsigned avg = s_frames ? s_draw_us / s_frames : 0;
        ESP_LOGI(TAG, "heap free %u min %u largest %u | %u frames/10s, draw %u us/frame",
                 heap_caps_get_free_size(MALLOC_CAP_8BIT), heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
                 heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)s_frames, avg);
        cyd_log_printf("heap %u min %u frames %u draw %u us\n", heap_caps_get_free_size(MALLOC_CAP_8BIT),
                       heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT), (unsigned)s_frames, avg);
        s_frames = s_draw_us = 0;
    }
}

static void zoom_set(int i)
{
    s_zi = i;
    for (int k = 0; k < 3; k++) {
        lv_obj_set_style_bg_color(s_zbtn[k], lv_color_hex(k == i ? 0x0090C0 : 0x303840), 0);
    }
    nav_ui_mark(NAV_DIRTY_MAP);
}

static void zoom_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i == s_zi) return;
    zoom_set(i);
    nav_send_zoom();
}

static lv_obj_t *label(lv_obj_t *p, const lv_font_t *f, uint32_t color)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

void nav_ui_build(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(BG_COLOR), 0);

    s_map = lv_obj_create(scr);
    lv_obj_remove_style_all(s_map);
    lv_obj_set_size(s_map, 320, 240);
    lv_obj_set_pos(s_map, 0, 0);
    lv_obj_set_style_bg_color(s_map, lv_color_hex(BG_COLOR), 0);
    lv_obj_set_style_bg_opa(s_map, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_map, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_map, map_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, 320, BAR_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_icon = lv_obj_create(bar);
    lv_obj_remove_style_all(s_icon);
    lv_obj_set_size(s_icon, 52, 52);
    lv_obj_set_pos(s_icon, 4, 2);
    lv_obj_add_event_cb(s_icon, icon_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    s_dist = label(bar, &lv_font_montserrat_24, 0xFFFFFF);
    lv_obj_set_pos(s_dist, 62, 2);
    s_name = label(bar, &lv_font_montserrat_14, 0xC8D0D8);
    lv_obj_set_pos(s_name, 62, 34);
    lv_obj_set_width(s_name, 250);
    lv_label_set_long_mode(s_name, LV_LABEL_LONG_DOT);
    s_remain = label(bar, &lv_font_montserrat_12, 0x90A0B0);
    lv_obj_set_style_text_align(s_remain, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(s_remain, LV_ALIGN_TOP_RIGHT, -4, 2);

    lv_obj_t *lb = cyd_launcher_button(scr);
    lv_obj_align(lb, LV_ALIGN_BOTTOM_LEFT, 2, -2);
    s_speed = label(scr, &lv_font_montserrat_24, 0xFFFFFF);
    lv_obj_align(s_speed, LV_ALIGN_BOTTOM_LEFT, 4, -34);
    lv_label_set_text(s_speed, "0 km/h");
    s_ble = label(scr, &lv_font_montserrat_12, 0xC0A040);
    lv_obj_align(s_ble, LV_ALIGN_BOTTOM_LEFT, 4, -62);

    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_btn_create(scr);
        lv_obj_set_size(b, 46, 30);
        lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, -2 - (2 - i) * 50, -2);
        lv_obj_t *l = lv_label_create(b);
        char t[8];
        snprintf(t, sizeof t, "%u", ZOOMS[i]);
        lv_label_set_text(l, t);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, zoom_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_zbtn[i] = b;
    }

    s_wait = lv_label_create(scr);
    lv_label_set_text(s_wait, "Waiting for phone (CYD-Nav)");
    lv_obj_set_style_bg_color(s_wait, lv_color_hex(0x202830), 0);
    lv_obj_set_style_bg_opa(s_wait, LV_OPA_80, 0);
    lv_obj_set_style_pad_all(s_wait, 6, 0);
    lv_obj_set_style_radius(s_wait, 4, 0);
    lv_obj_align(s_wait, LV_ALIGN_CENTER, 0, -10);

    zoom_set(cyd_cfg_int("zoom", 200) == 100 ? 0 : cyd_cfg_int("zoom", 200) == 500 ? 2 : 1);
    update_text();
    update_status();
    lv_timer_create(tick_cb, FRAME_MS, NULL);
    ESP_LOGI(TAG, "ui up");
}
