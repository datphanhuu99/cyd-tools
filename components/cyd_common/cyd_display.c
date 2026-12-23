/* Driver ILI9341 tối giản qua spi_master (HSPI = SPI2_HOST). */
#include "cyd.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static spi_device_handle_t s_lcd;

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

void cyd_display_init(lv_disp_drv_t *drv, int madctl, bool invert)
{
    (void)drv;
    gpio_set_direction(CYD_LCD_DC, GPIO_MODE_OUTPUT);
    gpio_set_direction(CYD_LCD_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(CYD_LCD_BL, 0);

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

    lcd_cmd(0x01, NULL, 0); /* SWRESET */
    vTaskDelay(pdMS_TO_TICKS(120));
    lcd_cmd(0x11, NULL, 0); /* SLPOUT */
    vTaskDelay(pdMS_TO_TICKS(120));
    uint8_t colmod = 0x55; /* 16 bit */
    lcd_cmd(0x3A, &colmod, 1);
    uint8_t mad = (uint8_t)madctl;
    lcd_cmd(0x36, &mad, 1);
    lcd_cmd(invert ? 0x21 : 0x20, NULL, 0);
    lcd_cmd(0x29, NULL, 0); /* DISPON */
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(CYD_LCD_BL, 1);
}

void cyd_display_flush(lv_disp_drv_t *drv, const lv_area_t *a, lv_color_t *px)
{
    uint8_t col[4] = {a->x1 >> 8, a->x1 & 0xFF, a->x2 >> 8, a->x2 & 0xFF};
    uint8_t row[4] = {a->y1 >> 8, a->y1 & 0xFF, a->y2 >> 8, a->y2 & 0xFF};
    lcd_cmd(0x2A, col, 4);
    lcd_cmd(0x2B, row, 4);
    uint8_t c = 0x2C;
    spi_transaction_t t = {.length = 8, .tx_buffer = &c, .user = (void *)0};
    spi_device_polling_transmit(s_lcd, &t);
    size_t n = (size_t)(a->x2 - a->x1 + 1) * (a->y2 - a->y1 + 1) * 2;
    spi_transaction_t d = {.length = n * 8, .tx_buffer = px, .user = (void *)1};
    spi_device_transmit(s_lcd, &d); /* DMA, chờ xong (CPU nhả trong lúc chờ) */
    lv_disp_flush_ready(drv);
}
