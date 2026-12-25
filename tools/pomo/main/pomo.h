/* pomo: máy trạng thái Pomodoro, không phụ thuộc ESP-IDF/LVGL (test được trên PC).
 * Dùng đồng hồ đơn điệu (ms từ lúc khởi động) nên việc chỉnh giờ NTP không làm lệch bộ đếm. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { PH_WORK, PH_SHORT, PH_LONG } phase_t;
typedef enum { ST_IDLE, ST_RUN, ST_PAUSE, ST_ALARM } state_t;

typedef struct {
    uint8_t work, brk, lbrk; /* phút */
    uint8_t rounds;          /* số lần làm việc trước khi nghỉ dài */
    bool autostart;          /* hết thời gian báo mà không ai bấm: tự sang pha kế */
} pomo_cfg_t;

typedef struct {
    pomo_cfg_t cfg;
    phase_t phase;
    state_t state;
    uint8_t done;      /* số lần làm việc xong trong vòng hiện tại */
    uint16_t total;    /* tổng số lần làm việc xong từ lúc mở */
    int64_t deadline;  /* ST_RUN: hết giờ; ST_ALARM: hết thời gian báo */
    int64_t left;      /* ms còn lại khi IDLE/PAUSE */
} pomo_t;

#define POMO_ALARM_MS 60000

void pomo_init(pomo_t *p, const pomo_cfg_t *c);
void pomo_set_cfg(pomo_t *p, const pomo_cfg_t *c); /* pha đang chạy giữ nguyên, đang chờ thì đổi ngay */
void pomo_toggle(pomo_t *p, int64_t now);          /* Bắt đầu / Tạm dừng / Tiếp; đang báo: xác nhận */
void pomo_skip(pomo_t *p, int64_t now);            /* bỏ qua pha hiện tại (không tính là xong) */
void pomo_reset(pomo_t *p);
bool pomo_tick(pomo_t *p, int64_t now); /* true đúng một lần khi vừa hết giờ -> bắt đầu báo */
int64_t pomo_left(const pomo_t *p, int64_t now);
int64_t pomo_length(const pomo_t *p); /* độ dài pha hiện tại, ms */
phase_t pomo_next(const pomo_t *p);   /* pha sẽ tới sau pha hiện tại */
