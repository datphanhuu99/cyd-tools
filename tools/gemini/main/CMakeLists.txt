idf_component_register(SRCS "main.c" "settings.c" "net.c" "web.c" "gemini.c" "audio.c"
                       INCLUDE_DIRS "."
                       REQUIRES cyd_ui driver app_update nvs_flash esp_wifi esp_netif esp_event
                                esp_http_client esp_http_server esp_websocket_client mbedtls mdns lwip
                       EMBED_TXTFILES "google_roots.pem")
