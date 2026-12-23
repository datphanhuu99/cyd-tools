idf_component_register(SRCS "cyd.c" "cyd_display.c" "cyd_touch.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lvgl__lvgl app_update fatfs sdmmc json nvs_flash esp_timer spi_flash
                       PRIV_REQUIRES driver vfs)
