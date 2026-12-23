/*
 * nav: màn dẫn đường cho CYD. Điện thoại (app Android, hoặc scripts/nav-sim.py) gửi bản đồ cục bộ,
 * lộ trình, vị trí/hướng và chỉ dẫn rẽ qua BLE (docs/nav-protocol.md); CYD vẽ bản đồ heading-up.
 * Không dùng chân ngoài. Config /sd/config.json: {"nav": {"zoom": 200, "nav_demo": 0}}
 */
#include "cyd.h"
#include "cyd_link.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nav.h"

static const char *TAG = "nav";

static void heap_log(const char *what)
{
    ESP_LOGI(TAG, "%s: heap free %u largest %u", what, heap_caps_get_free_size(MALLOC_CAP_8BIT),
             heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    cyd_log_printf("%s: heap free %u\n", what, heap_caps_get_free_size(MALLOC_CAP_8BIT));
}

void app_main(void)
{
    ESP_ERROR_CHECK(cyd_init("nav"));
    heap_log("after cyd_init");
    nav_proto_init();
    cyd_lock(-1);
    nav_ui_build();
    cyd_unlock();
    nav_ble_start();
    nav_demo_start(); /* sau BLE: cần hàng đợi gói */
    /* UART0 rảnh -> bật link: cyd-push.py đẩy fw / CYDBOOT về launcher được khi đang chạy nav */
    cyd_link_start(&(cyd_link_cfg_t){0});
    heap_log("after BLE+UI");
}
