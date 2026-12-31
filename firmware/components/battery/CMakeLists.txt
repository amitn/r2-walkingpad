idf_component_register(
    SRCS "battery.c" "battery_level.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_adc
)
