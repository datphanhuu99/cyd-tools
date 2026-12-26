/* cyd_bsp: XPT2046 bit-bang. CYD nối touch vào chân riêng (25/32/39/33), không chung bus
 * với màn; VSPI dành cho thẻ SD nên đọc touch bằng GPIO (đủ nhanh cho UI).
 * Mỗi lần đọc lấy 7 mẫu X/Y, dùng trung vị, bỏ lần đọc nếu các mẫu giữa lệch nhiều
 * (nhiễu lúc chạm/nhả). Chống rung + hiệu chỉnh ở cyd_ui. */
#include <stdlib.h>
#include "cyd_bsp.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define NSAMP 7
#define MAX_SPREAD 80 /* chênh lệch tối đa giữa các mẫu giữa (đơn vị raw) */

static int s_zmin = 50;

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

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

void cyd_tp_init(int z_min)
{
    s_zmin = z_min;
    gpio_config_t out = {.pin_bit_mask = (1ULL << CYD_TP_CLK) | (1ULL << CYD_TP_MOSI) | (1ULL << CYD_TP_CS),
                         .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_config_t in = {.pin_bit_mask = (1ULL << CYD_TP_MISO) | (1ULL << CYD_TP_IRQ), .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
    gpio_set_level(CYD_TP_CS, 1);
    gpio_set_level(CYD_TP_CLK, 0);
}

bool cyd_tp_touching(void) { return gpio_get_level(CYD_TP_IRQ) == 0; }

bool cyd_tp_read_raw(int *rx, int *ry, bool *irq_low_out)
{
    /* PENIRQ xuống thấp khi có chạm (chỉ đúng khi chip ở power-down, tức trước khi chọn CS) */
    bool irq_low = cyd_tp_touching();
    if (irq_low_out) *irq_low_out = irq_low;
    if (!irq_low) return false;
    int xs[NSAMP], ys[NSAMP];
    gpio_set_level(CYD_TP_CS, 0);
    int z1 = xpt_xfer(0xB1); /* Z2 đọc không ổn định trên CYD nên chỉ dùng Z1 + PENIRQ */
    xpt_xfer(0xD1);          /* mẫu đầu sau khi bật driver hay lệch -> bỏ */
    for (int i = 0; i < NSAMP; i++) {
        xs[i] = xpt_xfer(0xD1);
        ys[i] = xpt_xfer(0x91);
    }
    xpt_xfer(0x90); /* về power-down, bật lại IRQ */
    gpio_set_level(CYD_TP_CS, 1);
    if (z1 <= s_zmin) return false;
    /* chạm lỏng / vừa nhả: PENIRQ đã lên lại -> mẫu cuối không tin được */
    if (!cyd_tp_touching()) return false;
    qsort(xs, NSAMP, sizeof(int), cmp_int);
    qsort(ys, NSAMP, sizeof(int), cmp_int);
    if (xs[NSAMP / 2] == 0 || ys[NSAMP / 2] == 0) return false;
    if (xs[NSAMP - 2] - xs[1] > MAX_SPREAD || ys[NSAMP - 2] - ys[1] > MAX_SPREAD) return false;
    *rx = xs[NSAMP / 2];
    *ry = ys[NSAMP / 2];
    return true;
}

bool cyd_tp_held(int ms)
{
    for (int i = 0; i < ms / 10; i++) {
        if (!cyd_tp_touching()) return false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

void cyd_tp_wait_release(void)
{
    int up = 0;
    while (up < 10) {
        up = cyd_tp_touching() ? 0 : up + 1;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void cyd_tp_pin_restore(void)
{
    gpio_reset_pin(CYD_TP_CLK);
    gpio_set_direction(CYD_TP_CLK, GPIO_MODE_OUTPUT);
    gpio_set_level(CYD_TP_CLK, 0);
}
