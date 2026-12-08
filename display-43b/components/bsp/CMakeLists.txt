idf_component_register(
    SRCS "bsp_common.cpp" "bsp_lcd43b.cpp"
    INCLUDE_DIRS "include"
    REQUIRES lvgl esp_lvgl_port esp_lcd_touch esp_driver_i2c esp_driver_gpio
    PRIV_REQUIRES esp_lcd esp_lcd_touch_gt911 esp_psram
)
