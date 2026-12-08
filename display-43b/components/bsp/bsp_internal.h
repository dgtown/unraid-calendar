// Shared between the board files and bsp_common.cpp. Not part of the API.
#pragma once

#include "lvgl.h"

// Installs the drag smoothing on the touch input and speeds up LVGL's touch
// reads and redraws. Call after the display and touch are added to LVGL.
void bsp_common_attach_touch(lv_display_t *disp, lv_indev_t *indev);
