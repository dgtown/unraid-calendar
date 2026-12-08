// Board support for the Waveshare ESP32-S3-Touch-LCD-4.3B: 800x480 RGB panel
// (ST7262), GT911 touch, CH422G IO expander, PCF85063 clock. Adapted from the
// smart alarm clock's 7C board file (dgtown/smart-alarm-clock), which has the
// same panel size and touch chip.
#pragma once

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BSP_BOARD_NAME      "ESP32-S3-Touch-LCD-4.3B"
#define BSP_I2C_PORT        I2C_NUM_0
#define BSP_I2C_SDA         GPIO_NUM_8   // touch, RTC and the CH422G share this bus
#define BSP_I2C_SCL         GPIO_NUM_9
#define BSP_TOUCH_INT       GPIO_NUM_4

#define BSP_LCD_H_RES       800
#define BSP_LCD_V_RES       480

// I2C bus, display, touch and LVGL. Call once at boot.
esp_err_t bsp_init(lv_display_t **out_display);

// Shared I2C bus (for the PCF85063 clock).
i2c_master_bus_handle_t bsp_i2c_bus(void);

// The 4.3B's backlight is switched by the CH422G (on or off, no dimming).
esp_err_t bsp_backlight_on(bool on);

// Turn the picture and touch 180 degrees (a stand that holds the board the
// other way up). Call with the display lock held, or before LVGL starts.
void bsp_display_flip(bool flipped);

// Touch reads that saw a finger, and short lifts during a drag that were
// smoothed over (both count up from boot).
void bsp_touch_counts(uint32_t *raw_pressed, uint32_t *bridged);

// LVGL is not thread safe: wrap LVGL calls from other tasks in these.
bool bsp_display_lock(uint32_t timeout_ms);
void bsp_display_unlock(void);

#ifdef __cplusplus
}
#endif
