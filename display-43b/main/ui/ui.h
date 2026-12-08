// Touch UI, adapted from the smart alarm clock (dgtown/smart-alarm-clock,
// main/ui). All functions here must run in the LVGL task (or under
// bsp_display_lock).
#pragma once

#include "lvgl.h"

// Layout sizes are written for the alarm clock's 480x320 screen. UI_S() scales
// one to this 800x480 screen (fonts are 1.5x too), as on the 7-inch clock.
#define UI_S(px) ((px) * 3 / 2)
#define UI_SCREEN_W 800
#define UI_SCREEN_H 480

// Create fonts and the theme, then show the calendar. Call once at boot.
void ui_init(lv_display_t *disp);

void screen_calendar_show();
void screen_settings_show();

// ---- shared helpers (ui_common.cpp) ----
extern const lv_font_t *ui_font_big;     // 48 px
extern const lv_font_t *ui_font_title;   // 42 px
extern const lv_font_t *ui_font_text;    // 30 px
extern const lv_font_t *ui_font_small;   // 22 px

#define UI_COLOR_BG      lv_color_hex(0x000000)
#define UI_COLOR_PANEL   lv_color_hex(0x1C1C22)
#define UI_COLOR_TEXT    lv_color_hex(0xF2F2F2)
#define UI_COLOR_MUTED   lv_color_hex(0x8A8A93)
#define UI_COLOR_ACCENT  lv_color_hex(0xFFB347)

// Switch to `scr`, deleting the screen that was showing.
void ui_load(lv_obj_t *scr);

// A screen with a title bar and a button on the left (Back, or Settings when
// `left_symbol` says so). Returns the scrollable content column below the
// bar; *out_scr receives the screen itself.
lv_obj_t *ui_page_create(const char *title, const char *left_symbol, lv_event_cb_t on_left, lv_obj_t **out_scr);

// A full-width row with a caption on the left; returns the row to put a control in.
lv_obj_t *ui_row_create(lv_obj_t *parent, const char *caption);

// "7:30 AM" or "07:30", following the 12/24-hour setting.
void ui_format_time(char *out, int len, int hour, int minute);

// A small dark button with a symbol or short text, for title bars.
lv_obj_t *ui_bar_button(lv_obj_t *scr, const char *text, lv_align_t align, int x, lv_event_cb_t cb);

// A timer that is deleted together with `scr`.
lv_timer_t *ui_screen_timer(lv_obj_t *scr, lv_timer_cb_t cb, uint32_t period_ms);
