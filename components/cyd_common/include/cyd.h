/*
 * cyd_common: thư viện dùng chung cho board CYD ESP32-2432S028R.
 * Màn ILI9341 (HSPI) + cảm ứng XPT2046 (bit-bang) + LVGL 8 + thẻ SD (VSPI)
 * + /sd/config.json + log /sd/<tool>/log + quay về launcher.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "esp_err.h"
#include "lvgl.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Chân cố định của board ---- */
#define CYD_LCD_MOSI 13
#define CYD_LCD_MISO 12
#define CYD_LCD_SCLK 14
#define CYD_LCD_CS 15
#define CYD_LCD_DC 2
#define CYD_LCD_BL 21
#define CYD_TP_CLK 25
#define CYD_TP_MOSI 32
#define CYD_TP_MISO 39
#define CYD_TP_CS 33
#define CYD_TP_IRQ 36
#define CYD_SD_SCK 18
#define CYD_SD_MISO 19
#define CYD_SD_MOSI 23
#define CYD_SD_CS 5
#define CYD_LED_R 4
#define CYD_LED_G 16
#define CYD_LED_B 17
#define CYD_BOOT_BTN 0
/* Chân trống cho tool (CN1 + P3) */
#define CYD_IO22 22
#define CYD_IO27 27
#define CYD_IO35 35 /* chỉ input */

#define CYD_HRES 320
#define CYD_VRES 240
#define CYD_SD_MOUNT "/sd"

/* Khởi tạo toàn bộ: NVS, kiểm tra BOOT/crash (tool), màn, touch, LVGL task, SD, config.
 * tool_name: "launcher" cho launcher, tên ngắn (vd "comm") cho tool. */
esp_err_t cyd_init(const char *tool_name);

/* Khoá LVGL (đệ quy). Bắt buộc khi gọi lv_* ngoài callback LVGL. */
bool cyd_lock(int timeout_ms);
void cyd_unlock(void);

bool cyd_sd_mounted(void);
/* Gốc /sd/config.json (NULL nếu không có). Không free. */
cJSON *cyd_config(void);
/* Đọc config: section "tool" rồi tới gốc. vd cyd_cfg_int("uart_baud", 115200) */
int cyd_cfg_int(const char *key, int def);
const char *cyd_cfg_str(const char *key, const char *def);

/* Log ra /sd/<tool>/log/<nnnn>.txt (file mới mỗi lần boot). Không có SD thì bỏ qua. */
void cyd_log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void cyd_log_write(const void *data, size_t len);
void cyd_log_flush(void);
const char *cyd_log_path(void); /* "" nếu chưa mở */

/* Đặt boot về factory (xoá otadata) rồi restart. Không trả về. */
void cyd_return_to_launcher(void) __attribute__((noreturn));
/* Nút chuẩn "<- Launcher" (góc trên trái của parent). */
lv_obj_t *cyd_launcher_button(lv_obj_t *parent);

/* LED RGB (active low), 0/1 */
void cyd_led(bool r, bool g, bool b);

/* Dùng nội bộ */
void cyd_display_init(lv_disp_drv_t *drv, int madctl, bool invert);
void cyd_display_flush(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *px);
void cyd_touch_init(void);
void cyd_touch_read(lv_indev_drv_t *drv, lv_indev_data_t *data);
/* Màn hiệu chỉnh 3 điểm (chặn tới khi xong), lưu NVS dùng chung mọi tool */
bool cyd_touch_calibrate(void);
bool cyd_touch_calibrated(void);
bool cyd_touch_held(int ms); /* đang chạm liên tục ms mili-giây */

#ifdef __cplusplus
}
#endif
