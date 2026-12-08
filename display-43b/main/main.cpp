// Calendar display for the Waveshare ESP32-S3-Touch-LCD-4.3B. It shows the
// calendar a phone ("Send to display" page) or computer (send_to_display.py)
// sends over Bluetooth, like the Cheap Yellow Display's cyd-ble build, with the
// smart alarm clock's LVGL calendar screens.
#include <ctime>

#include "ble_link.h"
#include "bsp.h"
#include "calendar.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "rtc.h"
#include "settings.h"
#include "ui.h"

static const char *TAG = "app";

extern "C" void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    settings_init();  // also sets the time zone from the last sender
    calendar_init();

    lv_display_t *disp = nullptr;
    ESP_ERROR_CHECK(bsp_init(&disp));
    rtc_init();

    if (bsp_display_lock(0)) {
        bsp_display_flip(settings_get().flip);
        ui_init(disp);
        bsp_display_unlock();
    }

    ble_link_start();
    ESP_LOGI(TAG, "running");

    for (;;) {
        calendar_tick();  // a new day redraws the list
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
