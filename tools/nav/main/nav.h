/*
 * nav — dẫn đường qua BLE (giao thức: docs/nav-protocol.md).
 *  nav_ble   : NimBLE peripheral "CYD-Nav", RX -> hàng đợi gói, TX notify
 *  nav_proto : ghép gói -> bản tin, kho bản đồ/lộ trình 2 lớp (đổi sau MAP_END), trạng thái
 *  nav_ui    : vẽ bản đồ heading-up bằng LV_EVENT_DRAW_MAIN (không canvas), thanh thông tin, zoom
 *  nav_demo  : cảnh giả lập (giống scripts/nav-sim.py) bơm vào hàng đợi gói
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define NAV_PKT_MAX 247     /* 1 lần ghi (ATT MTU 247 - 3 = 244, dư) */
#define NAV_MSG_MAX 4096
/* Kho điểm: bản đồ đang vẽ nằm đầu pool, bản đồ mới ghi tiếp phía sau rồi dời lên đầu khi MAP_END.
 * Cũ + mới vừa pool -> đổi không nháy; không vừa -> bỏ bản cũ sớm (màn trống tới MAP_END). */
#define NAV_WAY_PTS 8000
#define NAV_WAYS 1500
#define NAV_ROUTE_PTS 3000
#define NAV_NAME_MAX 64

/* Bản tin điện thoại -> CYD */
enum { NAV_MAP_BEGIN = 1, NAV_WAY, NAV_MAP_END, NAV_ROUTE, NAV_POS, NAV_MANEUVER, NAV_CLEAR_ROUTE };
/* CYD -> điện thoại */
enum { NAV_HELLO = 0x81, NAV_ZOOM = 0x82, NAV_ACK_MAP = 0x83 };

typedef struct { int16_t x, y; } nav_pt_t; /* dm, x = Đông, y = Bắc */
typedef struct { uint16_t start; uint8_t n; uint8_t cls; } nav_way_t;

typedef struct {
    bool valid;
    uint16_t anchor, nways, npts;
    const nav_way_t *ways; /* way.start tính từ pts */
    const nav_pt_t *pts;
} nav_map_t;

typedef struct {
    uint16_t anchor, n; /* n = 0: không có lộ trình */
    const nav_pt_t *pts;
} nav_route_t;

/* Trạng thái hiển thị. Chỉ đọc/ghi khi giữ cyd_lock (renderer chạy trong task LVGL). */
typedef struct {
    nav_map_t map; /* đang vẽ */
    nav_route_t route;
    bool pos_ok;
    uint16_t pos_anchor;
    int16_t pos_x, pos_y;
    uint16_t heading; /* 0,1 độ */
    uint16_t speed;   /* cm/s */
    uint8_t acc;
    bool man_ok;
    uint8_t kind;
    uint16_t dist, eta;
    uint32_t remain;
    char name[NAV_NAME_MAX];
} nav_state_t;

extern nav_state_t g_nav;

/* Cờ thay đổi cho UI (đặt từ task parser, UI xoá) */
#define NAV_DIRTY_MAP 1u
#define NAV_DIRTY_POS 2u
#define NAV_DIRTY_MAN 4u
void nav_ui_mark(uint32_t bits);

/* nav_proto */
void nav_proto_init(void);
void nav_proto_packet(const uint8_t *p, int n); /* gọi từ task parser */
void nav_proto_link_lost(void); /* BLE ngắt: xoá pos/maneuver cũ */
/* Độ lệch (dm) để đổi điểm ở hệ anchor `from` sang hệ `to`. false nếu không biết anchor. */
bool nav_anchor_offset(uint16_t from, uint16_t to, float *dx, float *dy);

/* nav_ble */
typedef enum { NAV_BLE_OFF, NAV_BLE_ADV, NAV_BLE_CONN, NAV_BLE_READY } nav_ble_state_t;
void nav_ble_start(void);
nav_ble_state_t nav_ble_state(void);
bool nav_ble_inject(const uint8_t *p, int n); /* đưa 1 gói vào hàng đợi như nhận từ BLE */
void nav_send(uint8_t type, const uint8_t *body, int len); /* bản tin 1 gói, bỏ qua nếu chưa subscribe */
void nav_send_hello(void);
void nav_send_zoom(void);

/* nav_ui */
void nav_ui_build(void);
uint16_t nav_ui_zoom(void);

/* nav_demo */
void nav_demo_start(void);
bool nav_demo_on(void);
