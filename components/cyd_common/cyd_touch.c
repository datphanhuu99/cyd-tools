/* XPT2046 bit-bang: CYD nối touch vào chân riêng (25/32/39/33), không chung bus
 * với màn; VSPI dành cho thẻ SD nên đọc touch bằng GPIO (đủ nhanh cho UI). */
#include "cyd.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_log.h"

static int s_xmin, s_xmax, s_ymin, s_ymax, s_zmin;
static bool s_swap;

static uint16_t xpt_xfer(uint8_t cmd)
{
    for (int i = 7; i >= 0; i--) {
        gpio_set_level(CYD_TP_MOSI, (cmd >> i) & 1);
        gpio_set_level(CYD_TP_CLK, 1);
        esp_rom_delay_us(1);
        gpio_set_level(CYD_TP_CLK, 0);
        esp_rom_delay_us(1);
    }
    /* MOSI phải về 0 khi đọc: bit 1 trên DIN bị XPT2046 hiểu là START của lệnh mới */
    gpio_set_level(CYD_TP_MOSI, 0);
    uint16_t v = 0;
    for (int i = 0; i < 16; i++) {
        gpio_set_level(CYD_TP_CLK, 1);
        esp_rom_delay_us(1);
        v = (v << 1) | gpio_get_level(CYD_TP_MISO);
        gpio_set_level(CYD_TP_CLK, 0);
        esp_rom_delay_us(1);
    }
    return (v >> 3) & 0xFFF; /* bit 15 = busy, 14..3 = dữ liệu 12 bit */
}

void cyd_touch_init(void)
{
    gpio_config_t out = {.pin_bit_mask = (1ULL << CYD_TP_CLK) | (1ULL << CYD_TP_MOSI) | (1ULL << CYD_TP_CS),
                         .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_config_t in = {.pin_bit_mask = (1ULL << CYD_TP_MISO) | (1ULL << CYD_TP_IRQ), .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
    gpio_set_level(CYD_TP_CS, 1);
    gpio_set_level(CYD_TP_CLK, 0);
    /* Hiệu chỉnh mặc định (landscape, MADCTL 0x68, đo trên board thật); ghi đè bằng config.json */
    s_xmin = cyd_cfg_int("touch_x_min", 300);
    s_xmax = cyd_cfg_int("touch_x_max", 3750);
    s_ymin = cyd_cfg_int("touch_y_min", 350);
    s_ymax = cyd_cfg_int("touch_y_max", 3150);
    s_swap = cyd_cfg_int("touch_swap_xy", 1) != 0;
    s_zmin = cyd_cfg_int("touch_z_min", 50);

}

static int map_clamp(int v, int a, int b, int out)
{
    int r = (v - a) * out / (b - a);
    return r < 0 ? 0 : (r >= out ? out - 1 : r);
}

void cyd_touch_read(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    static int lx, ly;
    /* PENIRQ xuống thấp khi có chạm (chỉ đúng khi chip ở power-down, tức trước khi chọn CS) */
    bool irq_low = gpio_get_level(CYD_TP_IRQ) == 0;
    gpio_set_level(CYD_TP_CS, 0);
    int z1 = xpt_xfer(0xB1), z2 = xpt_xfer(0xC1);
    (void)z2;
    int z = irq_low ? z1 : 0; /* Z2 đọc không ổn định trên CYD nên không dùng công thức z1+4095-z2 */
    int x = 0, y = 0;
    if (z > s_zmin) {
        for (int i = 0; i < 4; i++) { /* lấy trung bình 4 mẫu */
            x += xpt_xfer(0xD1);
            y += xpt_xfer(0x91);
        }
        x /= 4;
        y /= 4;
    }
    xpt_xfer(0x90); /* về power-down, bật lại IRQ */
    gpio_set_level(CYD_TP_CS, 1);
    if (z > s_zmin && x > 0 && y > 0) {
        if (s_swap) { int t = x; x = y; y = t; }
        lx = map_clamp(x, s_xmin, s_xmax, CYD_HRES);
        ly = map_clamp(y, s_ymin, s_ymax, CYD_VRES);
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
    data->point.x = lx;
    data->point.y = ly;
}
