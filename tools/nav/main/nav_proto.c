/* nav_proto: ghép gói -> bản tin và cập nhật kho bản đồ / lộ trình (docs/nav-protocol.md). */
#include <math.h>
#include <string.h>
#include "cyd.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nav.h"

static const char *TAG = "nav";

nav_state_t g_nav;

/* Pool điểm (cấp từ heap: .bss không đủ chỗ vì BT giữ DRAM tĩnh). Bản đang vẽ (g_nav) luôn ở đầu pool,
 * bản đang nhận ở ngay sau. Renderer chỉ đọc g_nav khi giữ cyd_lock; mọi thay đổi vùng đang vẽ cũng giữ lock. */
static nav_pt_t *s_pts, *s_rpts;
static nav_way_t *s_ways;
static struct { uint16_t anchor, poff, woff, npts, nways; } s_bm; /* bản đồ đang nhận */
static struct { uint16_t anchor, off, n; } s_br;                  /* lộ trình đang nhận */
static bool s_map_rx;   /* đang nhận MAP_BEGIN..MAP_END */
static bool s_route_rx; /* đang nhận ROUTE part 0..last */
static uint8_t s_route_next;
static uint16_t s_map_dropped;

/* Bảng anchor -> lat/lon để đổi POS/ROUTE thuộc anchor mới sang bản đồ đang vẽ */
#define NANCH 4
static struct { bool used; uint16_t id; int32_t lat, lon; } s_anch[NANCH];
static int s_anch_next;

/* Ghép gói */
static uint8_t s_msg[NAV_MSG_MAX];
static int s_len = -1; /* -1: không ở giữa bản tin */
static uint8_t s_seq;

static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

void nav_proto_init(void)
{
    s_pts = heap_caps_malloc(NAV_WAY_PTS * sizeof(nav_pt_t), MALLOC_CAP_8BIT);
    s_ways = heap_caps_malloc(NAV_WAYS * sizeof(nav_way_t), MALLOC_CAP_8BIT);
    s_rpts = heap_caps_malloc(NAV_ROUTE_PTS * sizeof(nav_pt_t), MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(s_pts && s_ways && s_rpts ? ESP_OK : ESP_ERR_NO_MEM);
    g_nav.map.pts = s_pts;
    g_nav.map.ways = s_ways;
    g_nav.route.pts = s_rpts;
}

static void anchor_put(uint16_t id, int32_t lat, int32_t lon)
{
    for (int i = 0; i < NANCH; i++)
        if (s_anch[i].used && s_anch[i].id == id) {
            s_anch[i].lat = lat;
            s_anch[i].lon = lon;
            return;
        }
    s_anch[s_anch_next].used = true;
    s_anch[s_anch_next].id = id;
    s_anch[s_anch_next].lat = lat;
    s_anch[s_anch_next].lon = lon;
    s_anch_next = (s_anch_next + 1) % NANCH;
}

bool nav_anchor_offset(uint16_t from, uint16_t to, float *dx, float *dy)
{
    if (from == to) {
        *dx = *dy = 0;
        return true;
    }
    int a = -1, b = -1;
    for (int i = 0; i < NANCH; i++) {
        if (s_anch[i].used && s_anch[i].id == from) a = i;
        if (s_anch[i].used && s_anch[i].id == to) b = i;
    }
    if (a < 0 || b < 0) return false;
    const double M_PER_DEG = 111319.49; /* equirectangular, giống phía điện thoại */
    double lat0 = s_anch[b].lat * 1e-7 * M_PI / 180.0;
    *dx = (float)((s_anch[a].lon - s_anch[b].lon) * 1e-7 * cos(lat0) * M_PER_DEG * 10.0);
    *dy = (float)((s_anch[a].lat - s_anch[b].lat) * 1e-7 * M_PER_DEG * 10.0);
    return true;
}

static void on_map_begin(const uint8_t *b, int n)
{
    if (n < 10) return;
    uint16_t a = rd16(b);
    anchor_put(a, (int32_t)rd32(b + 2), (int32_t)rd32(b + 6));
    s_bm.anchor = a;
    s_bm.poff = g_nav.map.valid ? g_nav.map.npts : 0;
    s_bm.woff = g_nav.map.valid ? g_nav.map.nways : 0;
    s_bm.npts = s_bm.nways = 0;
    s_map_rx = true;
    s_map_dropped = 0;
}

/* Bản mới không vừa phần pool còn lại: bỏ bản đang vẽ, dời phần đã nhận lên đầu pool */
static void map_evict_front(void)
{
    cyd_lock(-1);
    g_nav.map.valid = false;
    g_nav.map.npts = g_nav.map.nways = 0;
    memmove(s_pts, s_pts + s_bm.poff, s_bm.npts * sizeof(nav_pt_t));
    memmove(s_ways, s_ways + s_bm.woff, s_bm.nways * sizeof(nav_way_t));
    cyd_unlock();
    s_bm.poff = s_bm.woff = 0;
    ESP_LOGW(TAG, "map pool full: old map dropped early");
    nav_ui_mark(NAV_DIRTY_MAP);
}

static void on_way(const uint8_t *b, int n)
{
    if (n < 4 || !s_map_rx || rd16(b) != s_bm.anchor) return;
    uint8_t cls = b[2], cnt = b[3];
    if (n < 4 + cnt * 4 || cnt < 2) return;
    if ((s_bm.poff + s_bm.npts + cnt > NAV_WAY_PTS || s_bm.woff + s_bm.nways >= NAV_WAYS) && (s_bm.poff || s_bm.woff))
        map_evict_front();
    if (s_bm.npts + cnt > NAV_WAY_PTS || s_bm.nways >= NAV_WAYS) {
        s_map_dropped++;
        return;
    }
    nav_way_t *w = &s_ways[s_bm.woff + s_bm.nways++];
    w->start = s_bm.npts;
    w->n = cnt;
    w->cls = cls > 6 ? 6 : cls;
    nav_pt_t *d = s_pts + s_bm.poff + s_bm.npts;
    const uint8_t *p = b + 4;
    for (int i = 0; i < cnt; i++, p += 4) {
        d[i].x = (int16_t)rd16(p);
        d[i].y = (int16_t)rd16(p + 2);
    }
    s_bm.npts += cnt;
}

static void on_map_end(const uint8_t *b, int n)
{
    if (n < 4 || !s_map_rx || rd16(b) != s_bm.anchor) return;
    uint16_t want = rd16(b + 2);
    s_map_rx = false;
    cyd_lock(-1); /* dời bản mới lên đầu pool (đè bản cũ) và đổi luôn */
    memmove(s_pts, s_pts + s_bm.poff, s_bm.npts * sizeof(nav_pt_t));
    memmove(s_ways, s_ways + s_bm.woff, s_bm.nways * sizeof(nav_way_t));
    g_nav.map.anchor = s_bm.anchor;
    g_nav.map.npts = s_bm.npts;
    g_nav.map.nways = s_bm.nways;
    g_nav.map.valid = true;
    cyd_unlock();
    ESP_LOGI(TAG, "map anchor %u: %u/%u ways, %u pts, dropped %u", s_bm.anchor, s_bm.nways, want, s_bm.npts,
             s_map_dropped);
    cyd_log_printf("map anchor %u: %u/%u ways %u pts dropped %u\n", s_bm.anchor, s_bm.nways, want, s_bm.npts,
                   s_map_dropped);
    nav_ui_mark(NAV_DIRTY_MAP);
    uint8_t ack[2] = {s_bm.anchor & 0xff, s_bm.anchor >> 8};
    nav_send(NAV_ACK_MAP, ack, 2);
}

static void on_route(const uint8_t *b, int n)
{
    if (n < 5) return;
    uint16_t a = rd16(b);
    uint8_t part = b[2], last = b[3], cnt = b[4];
    if (n < 5 + cnt * 4) return;
    if (part == 0) {
        s_br.anchor = a;
        s_br.off = g_nav.route.n;
        s_br.n = 0;
        s_route_rx = true;
    } else if (!s_route_rx || part != s_route_next || a != s_br.anchor) {
        s_route_rx = false; /* mất part: bỏ cả lộ trình đang nhận */
        return;
    }
    s_route_next = part + 1;
    if (s_br.off + s_br.n + cnt > NAV_ROUTE_PTS && s_br.off) { /* không vừa: bỏ lộ trình cũ sớm */
        cyd_lock(-1);
        g_nav.route.n = 0;
        memmove(s_rpts, s_rpts + s_br.off, s_br.n * sizeof(nav_pt_t));
        cyd_unlock();
        s_br.off = 0;
    }
    const uint8_t *p = b + 5;
    for (int i = 0; i < cnt && s_br.n < NAV_ROUTE_PTS; i++, p += 4) {
        s_rpts[s_br.off + s_br.n].x = (int16_t)rd16(p);
        s_rpts[s_br.off + s_br.n].y = (int16_t)rd16(p + 2);
        s_br.n++;
    }
    if (last) {
        s_route_rx = false;
        cyd_lock(-1);
        memmove(s_rpts, s_rpts + s_br.off, s_br.n * sizeof(nav_pt_t));
        g_nav.route.anchor = s_br.anchor;
        g_nav.route.n = s_br.n;
        cyd_unlock();
        ESP_LOGI(TAG, "route anchor %u: %u pts", s_br.anchor, s_br.n);
        nav_ui_mark(NAV_DIRTY_MAP);
    }
}

static void on_pos(const uint8_t *b, int n)
{
    if (n < 11) return;
    cyd_lock(-1);
    g_nav.pos_anchor = rd16(b);
    g_nav.pos_x = (int16_t)rd16(b + 2);
    g_nav.pos_y = (int16_t)rd16(b + 4);
    g_nav.heading = rd16(b + 6) % 3600;
    g_nav.speed = rd16(b + 8);
    g_nav.acc = b[10];
    g_nav.pos_ok = true;
    cyd_unlock();
    nav_ui_mark(NAV_DIRTY_POS);
}

static void on_maneuver(const uint8_t *b, int n)
{
    if (n < 9) return;
    cyd_lock(-1);
    g_nav.kind = b[0];
    g_nav.dist = rd16(b + 1);
    g_nav.remain = rd32(b + 3);
    g_nav.eta = rd16(b + 7);
    int k = 0;
    for (int i = 9; i < n && k < NAV_NAME_MAX - 1; i++) /* font chỉ có ASCII */
        g_nav.name[k++] = (b[i] >= 0x20 && b[i] < 0x7f) ? b[i] : '?';
    g_nav.name[k] = 0;
    g_nav.man_ok = true;
    cyd_unlock();
    nav_ui_mark(NAV_DIRTY_MAN);
}

static void handle(const uint8_t *m, int n)
{
    const uint8_t *b = m + 1;
    n -= 1;
    switch (m[0]) {
    case NAV_MAP_BEGIN: on_map_begin(b, n); break;
    case NAV_WAY: on_way(b, n); break;
    case NAV_MAP_END: on_map_end(b, n); break;
    case NAV_ROUTE: on_route(b, n); break;
    case NAV_POS: on_pos(b, n); break;
    case NAV_MANEUVER: on_maneuver(b, n); break;
    case NAV_CLEAR_ROUTE:
        cyd_lock(-1);
        g_nav.route.n = 0;
        s_route_rx = false;
        g_nav.man_ok = false;
        cyd_unlock();
        nav_ui_mark(NAV_DIRTY_MAP | NAV_DIRTY_MAN);
        break;
    default: ESP_LOGW(TAG, "unknown msg 0x%02x", m[0]);
    }
}

void nav_proto_packet(const uint8_t *p, int n)
{
    if (n < 2) return;
    uint8_t seq = p[0], fl = p[1];
    if (fl & 1) {
        if (s_len > 0) ESP_LOGW(TAG, "msg cut (new first)");
        s_len = 0;
    } else if (s_len >= 0 && seq != (uint8_t)(s_seq + 1)) {
        ESP_LOGW(TAG, "seq gap %u -> %u, drop msg", s_seq, seq);
        s_len = -1;
    }
    s_seq = seq;
    if (s_len < 0) return;
    n -= 2;
    if (s_len + n > NAV_MSG_MAX) {
        ESP_LOGW(TAG, "msg > %d, drop", NAV_MSG_MAX);
        s_len = -1;
        return;
    }
    memcpy(s_msg + s_len, p + 2, n);
    s_len += n;
    if (fl & 2) {
        if (s_len > 0) handle(s_msg, s_len);
        s_len = -1;
    }
}

/* BLE ngắt: bỏ vị trí/chỉ dẫn cũ để UI không hiện dữ liệu lỗi thời (bản đồ giữ lại) */
void nav_proto_link_lost(void)
{
    cyd_lock(-1);
    g_nav.pos_ok = false;
    g_nav.man_ok = false;
    cyd_unlock();
    nav_ui_mark(NAV_DIRTY_POS | NAV_DIRTY_MAN);
}
