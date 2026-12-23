idf_component_register(SRCS "main.c" "nav_ui.c" "nav_proto.c" "nav_ble.c" "nav_demo.c"
                       INCLUDE_DIRS "."
                       REQUIRES cyd_ui cyd_link bt nvs_flash)
