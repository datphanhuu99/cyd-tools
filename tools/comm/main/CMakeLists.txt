idf_component_register(SRCS "main.c" "can_mon.c" INCLUDE_DIRS "." REQUIRES cyd_ui driver app_update esp_ringbuf nvs_flash)
