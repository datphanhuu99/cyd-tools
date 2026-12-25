/* can_mon: thống kê + đệm frame CAN, không phụ thuộc LVGL/driver (test được trên PC).
 * Một task nhận gọi can_mon_push() (không chặn); UI và task ghi SD đọc ra theo nhịp riêng. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAN_MON_IDS 128   /* số ID khác nhau tối đa trong bảng */
#define CAN_MON_RECENT 16 /* số frame mới nhất giữ cho chế độ LOG */
#define CAN_MON_LINE 56   /* đủ cho dòng dài nhất của mọi hàm can_fmt_* (dump: 51 + NUL) */

typedef struct {
    uint64_t us; /* thời điểm nhận, us từ lúc khởi động */
    uint32_t id;
    uint8_t extd, rtr, dlc;
    uint8_t data[8];
} can_rec_t;

bool can_mon_init(size_t ring_len); /* ring_len: luỹ thừa của 2 */
void can_mon_reset(void);           /* xoá bảng + bộ đếm (chỉ gọi khi task nhận đã dừng) */
void can_mon_push(const can_rec_t *r);
size_t can_mon_pop(can_rec_t *out, size_t max); /* một task đọc duy nhất */
uint32_t can_mon_total(void);
uint32_t can_mon_ring_lost(void); /* frame không kịp ghi SD */

/* Frame mới kể từ *seen (tối đa CAN_MON_RECENT); *skipped = số frame bị bỏ qua, không hiện */
size_t can_mon_recent(can_rec_t *out, uint32_t *seen, uint32_t *skipped);

/* Bảng theo ID (tăng dần): "ID  DATA  frame/s". dt_ms = thời gian từ lần gọi trước. Trả về số ID. */
size_t can_mon_table(char *buf, size_t size, uint32_t dt_ms);

/* Trả về độ dài, có '\0' ở cuối */
size_t can_fmt_row(char *o, const can_rec_t *r);   /* "123      DE AD" cho màn hình */
size_t can_fmt_dump(char *o, const can_rec_t *r);  /* "(12.345678) can0 123#DEAD\n" kiểu candump -L */
size_t can_fmt_slcan(char *o, const can_rec_t *r); /* "t1232DEAD\r" */
