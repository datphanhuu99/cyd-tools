/*
 * cyd_ui — tầng 2 (giao diện), phụ thuộc cyd_bsp + cyd_sys + LVGL 8.3.
 *  - LVGL: flush ra cyd_lcd, indev = touch XPT2046 + hiệu chỉnh affine 3 điểm (NVS "cyd_touch/cal",
 *    dùng chung mọi tool), khoá đệ quy, task LVGL (core 1), tick, theme tối
 *  - màn hiệu chỉnh cảm ứng, nút chuẩn "<- Launcher"
 */
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"
#include "cyd_bsp.h"
#include "cyd_sys.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Khởi tạo màn (MADCTL/invert từ config: lcd_madctl, lcd_invert), touch, LVGL, task.
 * Gọi sau cyd_sys_init(). Nếu chưa hiệu chỉnh hoặc đang giữ tay trên màn -> màn hiệu chỉnh. */
esp_err_t cyd_ui_init(void);

/* Khoá LVGL (đệ quy). Bắt buộc khi gọi lv_* ngoài callback LVGL. timeout_ms < 0: chờ mãi. */
bool cyd_lock(int timeout_ms);
void cyd_unlock(void);

/* Nút chuẩn "<- Launcher" (góc trên trái của parent). */
lv_obj_t *cyd_launcher_button(lv_obj_t *parent);

/* Màn hiệu chỉnh 3 điểm (chặn tới khi xong, gọi từ task khác task LVGL), lưu NVS */
bool cyd_touch_calibrate(void);
bool cyd_touch_calibrated(void);
bool cyd_touch_held(int ms); /* đang chạm liên tục ms mili-giây */

/* Thống kê thời gian khung hình LVGL (us) từ lần đọc trước; đọc xong thì xoá. */
void cyd_ui_frame_stats(uint32_t *max_us, uint32_t *avg_us, uint32_t *n);

/* Dùng nội bộ cyd_ui */
void cyd_touch_init(void);
void cyd_touch_read(lv_indev_drv_t *drv, lv_indev_data_t *data);

#ifdef __cplusplus
}
#endif
