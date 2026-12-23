/* cyd_bsp: LED RGB + đèn nền. */
#include "cyd_bsp.h"
#include "driver/gpio.h"

void cyd_led_init(void)
{
    gpio_config_t led = {.pin_bit_mask = (1ULL << CYD_LED_R) | (1ULL << CYD_LED_G) | (1ULL << CYD_LED_B),
                         .mode = GPIO_MODE_OUTPUT};
    gpio_config(&led);
    cyd_led(0, 0, 0);
}

void cyd_led(bool r, bool g, bool b)
{
    gpio_set_level(CYD_LED_R, !r);
    gpio_set_level(CYD_LED_G, !g);
    gpio_set_level(CYD_LED_B, !b);
}

void cyd_lcd_backlight(bool on)
{
    gpio_set_direction(CYD_LCD_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(CYD_LCD_BL, on);
}
