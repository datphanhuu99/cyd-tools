idf_component_register(SRCS "cyd_bsp.c" "cyd_lcd.c" "cyd_tp.c"
                       INCLUDE_DIRS "include"
                       REQUIRES driver
                       PRIV_REQUIRES esp_timer)
