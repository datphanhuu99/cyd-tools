/* cyd_bsp: driver ILI9341 tối giản qua spi_master (HSPI = SPI2_HOST). */
#include "cyd_bsp.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static spi_device_handle_t s_lcd;
static int64_t s_reset_at; /* thời điểm gửi SWRESET (us) */

static void IRAM_ATTR lcd_pre_cb(spi_transaction_t *t)
{
    gpio_set_level(CYD_LCD_DC, (int)(intptr_t)t->user);
}

static void lcd_cmd(uint8_t cmd, const uint8_t *data, int len)
{
    spi_transaction_t t = {.length = 8, .tx_buffer = &cmd, .user = (void *)0};
    spi_device_polling_transmit(s_lcd, &t);
    if (len > 0) {
        spi_transaction_t d = {.length = len * 8, .tx_buffer = data, .user = (void *)1};
        spi_device_polling_transmit(s_lcd, &d);
    }
}

/* Chờ tới khi đã qua ms mili-giây kể từ mốc t0 */
static void wait_since(int64_t t0, int ms)
{
    int64_t left = t0 + ms * 1000LL - esp_timer_get_time();
    if (left > 0) vTaskDelay(pdMS_TO_TICKS((left + 999) / 1000));
}

void cyd_lcd_begin(void)
{
    if (s_lcd) return;
    gpio_set_direction(CYD_LCD_DC, GPIO_MODE_OUTPUT);
    cyd_lcd_backlight(false);
    spi_bus_config_t bus = {
        .mosi_io_num = CYD_LCD_MOSI,
        .miso_io_num = CYD_LCD_MISO,
        .sclk_io_num = CYD_LCD_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = CYD_HRES * 40 * 2 + 8,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    spi_device_interface_config_t dev = {
        .clock_speed_hz = 40 * 1000 * 1000,
        .mode = 0,
        .spics_io_num = CYD_LCD_CS,
        .queue_size = 4,
        .pre_cb = lcd_pre_cb,
        .flags = SPI_DEVICE_NO_DUMMY,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &s_lcd));
    lcd_cmd(0x01, NULL, 0); /* SWRESET: cần 120 ms trước SLPOUT */
    s_reset_at = esp_timer_get_time();
}

void cyd_lcd_init(int madctl, bool invert)
{
    cyd_lcd_begin();
    wait_since(s_reset_at, 120);
    lcd_cmd(0x11, NULL, 0); /* SLPOUT: datasheet cần 5 ms trước lệnh kế tiếp */
    int64_t t = esp_timer_get_time();
    wait_since(t, 10);
    uint8_t colmod = 0x55; /* 16 bit */
    lcd_cmd(0x3A, &colmod, 1);
    uint8_t mad = (uint8_t)madctl;
    lcd_cmd(0x36, &mad, 1);
    lcd_cmd(invert ? 0x21 : 0x20, NULL, 0);
    /* GRAM sau reset là rác/trắng: tô đen trước DISPON + đèn nền để khởi động không chớp. */
    enum { ROWS = 10 };
    uint16_t *z = heap_caps_calloc(CYD_HRES * ROWS, 2, MALLOC_CAP_DMA);
    if (z) {
        for (int y = 0; y < CYD_VRES; y += ROWS) cyd_lcd_draw(0, y, CYD_HRES - 1, y + ROWS - 1, z);
        heap_caps_free(z);
    }
    lcd_cmd(0x29, NULL, 0); /* DISPON */
    wait_since(t, 20);
    /* đèn nền: cyd_ui bật sau khung LVGL đầu tiên (dùng bsp trần thì tự gọi cyd_lcd_backlight) */
}

void cyd_lcd_draw(int x1, int y1, int x2, int y2, const void *px)
{
    uint8_t col[4] = {x1 >> 8, x1 & 0xFF, x2 >> 8, x2 & 0xFF};
    uint8_t row[4] = {y1 >> 8, y1 & 0xFF, y2 >> 8, y2 & 0xFF};
    lcd_cmd(0x2A, col, 4);
    lcd_cmd(0x2B, row, 4);
    uint8_t c = 0x2C;
    spi_transaction_t t = {.length = 8, .tx_buffer = &c, .user = (void *)0};
    spi_device_polling_transmit(s_lcd, &t);
    size_t n = (size_t)(x2 - x1 + 1) * (y2 - y1 + 1) * 2;
    spi_transaction_t d = {.length = n * 8, .tx_buffer = px, .user = (void *)1};
    spi_device_transmit(s_lcd, &d); /* DMA, chờ xong (CPU nhả trong lúc chờ) */
}
