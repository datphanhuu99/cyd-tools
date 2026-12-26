idf_component_register(SRCS "cyd_ui.c" "cyd_touch.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lvgl__lvgl cyd_bsp cyd_sys cyd_settings
                       PRIV_REQUIRES nvs_flash esp_timer)
