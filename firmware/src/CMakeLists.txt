idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES battery bsp pad pad_ble ui nvs_flash esp_timer lvgl esp_lvgl_port
)
