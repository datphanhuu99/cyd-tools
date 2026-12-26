idf_component_register(SRCS "main.c" "cmds.c" "gemini_web.c" "gemini.c"
                       INCLUDE_DIRS "."
                       REQUIRES cyd_ui cyd_net cyd_settings cyd_audio cyd_link driver nvs_flash
                                esp_http_client esp_websocket_client mbedtls
                       EMBED_TXTFILES "google_roots.pem")
