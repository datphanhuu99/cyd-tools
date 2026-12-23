idf_component_register(SRCS "cyd_fwstore.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cyd_sys
                       PRIV_REQUIRES app_update spi_flash esp_timer esp_rom)
