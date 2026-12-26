idf_component_register(SRCS "cyd_sys.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cyd_bsp json app_update esp_common
                       PRIV_REQUIRES heap driver fatfs sdmmc vfs nvs_flash esp_timer spi_flash)
