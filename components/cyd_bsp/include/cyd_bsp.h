/*
 * cyd_bsp — tầng 0 (phần cứng) của board CYD ESP32-2432S028R.
 * Chỉ phụ thuộc driver ESP-IDF: KHÔNG LVGL, KHÔNG SD/NVS.
 *  - sơ đồ chân cố định + kích thước màn
 *  - LED RGB (active low), đèn nền
 *  - ILI9341 qua HSPI (SPI2): cyd_lcd_begin() (reset, không chặn) -> cyd_lcd_init() -> cyd_lcd_draw()
 *  - XPT2046 bit-bang (chân riêng): đọc toạ độ thô đã lọc trung vị; việc đổi sang toạ độ
 *    màn hình + hiệu chỉnh nằm ở cyd_ui.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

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
#define CYD_SPK_DAC 26 /* loa: DAC2 (qua ampli) */
/* CHÂN DÙNG CHUNG: GPIO25 = CYD_TP_CLK (touch) = DAC1. Ai bật DAC1 phải gọi cyd_tp_pin_restore() sau đó. */
/* Chân trống cho tool (CN1 + P3) */
#define CYD_IO22 22
#define CYD_IO27 27
#define CYD_IO35 35 /* chỉ input */

#define CYD_HRES 320
#define CYD_VRES 240

/* LED RGB, 0/1. cyd_led_init() cấu hình GPIO và tắt LED. */
void cyd_led_init(void);
void cyd_led(bool r, bool g, bool b);

/* Màn ILI9341. cyd_lcd_begin(): khởi tạo SPI + gửi SWRESET rồi trả về ngay, để việc khác
 * (mount SD...) chạy trong lúc màn tự reset. cyd_lcd_init(): chờ đủ thời gian reset,
 * SLPOUT, đặt MADCTL/invert, bật màn + đèn nền (tự gọi begin nếu chưa gọi). */
void cyd_lcd_begin(void);
void cyd_lcd_init(int madctl, bool invert);
/* Vẽ vùng [x1..x2]x[y1..y2], px = RGB565 (đã swap byte). Chặn tới khi DMA xong. */
void cyd_lcd_draw(int x1, int y1, int x2, int y2, const void *px);
void cyd_lcd_backlight(bool on);

/* Cảm ứng XPT2046 (toạ độ thô 12 bit). z_min: ngưỡng lực nhấn Z1. */
void cyd_tp_init(int z_min);
/* Trả GPIO25 (CLK touch) về GPIO output mức thấp sau khi bị mạch khác (DAC1/RTC) chiếm. */
void cyd_tp_pin_restore(void);
/* true nếu đang chạm và mẫu ổn định (*rx,*ry = trung vị 7 mẫu). irq_low (có thể NULL):
 * PENIRQ đang thấp (có chạm nhưng mẫu có thể bị loại vì nhiễu). */
bool cyd_tp_read_raw(int *rx, int *ry, bool *irq_low);
bool cyd_tp_touching(void);   /* PENIRQ thấp */
bool cyd_tp_held(int ms);     /* chạm liên tục ms mili-giây (chặn) */
void cyd_tp_wait_release(void);

#ifdef __cplusplus
}
#endif
