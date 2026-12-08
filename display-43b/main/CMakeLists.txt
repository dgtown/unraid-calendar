idf_component_register(
    SRCS "main.cpp"
         "ble_link.cpp"
         "calendar.cpp"
         "calendar_parse.cpp"
         "rtc.cpp"
         "settings.cpp"
         "ui/ui_common.cpp"
         "ui/screen_calendar.cpp"
         "ui/screen_settings.cpp"
    INCLUDE_DIRS "." "ui"
    REQUIRES bsp lvgl nvs_flash bt esp_timer esp_partition esp_driver_i2c esp_app_format json esp_rom
)
# Dates and keys are printed into small, sized buffers on purpose.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)
