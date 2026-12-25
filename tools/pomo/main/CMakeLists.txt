idf_component_register(SRCS "main.c" "pomo.c" "cat.c" "tune.c" "music.c" "net.c"
                       INCLUDE_DIRS "."
                       REQUIRES cyd_ui cyd_link driver nvs_flash esp_wifi esp_netif esp_event lwip)
