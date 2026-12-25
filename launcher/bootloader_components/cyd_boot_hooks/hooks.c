/* Hook bootloader (chung cho mọi firmware, vì chip chỉ có một bootloader, nạp cùng launcher).
 * Sau reset IO21 (đèn nền) thả nổi ~1 s tới khi app chạy -> đèn sáng trên màn vừa reset (trắng) = chớp.
 * Kéo IO21 xuống ngay từ đầu; LED RGB (active low, IO4/16/17) lên 1 = tắt. */
#include "soc/gpio_struct.h"
#include "soc/gpio_periph.h"
#include "esp_rom_gpio.h"

void bootloader_hooks_include(void) {}

static void out(int pin, int level)
{
    esp_rom_gpio_pad_select_gpio(pin);
    if (level) GPIO.out_w1ts = 1u << pin;
    else GPIO.out_w1tc = 1u << pin;
    GPIO.enable_w1ts = 1u << pin;
}

void bootloader_before_init(void)
{
    out(21, 0);
    out(4, 1);
    out(16, 1);
    out(17, 1);
}
