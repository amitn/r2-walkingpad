idf_component_register(
    SRCS "ui.c" "fonts/font_digits.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "fonts"
    REQUIRES lvgl
)
