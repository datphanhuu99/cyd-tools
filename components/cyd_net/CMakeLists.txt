idf_component_register(SRCS "cyd_net.c" "cyd_net_web.c" "cyd_net_ui.c"
                       INCLUDE_DIRS "include"
                       REQUIRES cyd_ui cyd_settings esp_http_server
                       PRIV_REQUIRES esp_wifi esp_netif esp_event mdns lwip nvs_flash)
