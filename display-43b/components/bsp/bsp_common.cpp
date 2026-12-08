// Board support shared code: LVGL's memory, smoothing of touch drags, and the
// LVGL timing tweaks. Taken from the smart alarm clock (dgtown/smart-alarm-clock,
// components/bsp/bsp_common.cpp). bsp_lcd43b.cpp calls bsp_common_attach_touch()
// once its display and touch are added to LVGL.
#include "bsp.h"
#include "bsp_internal.h"

#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"

// ---- LVGL's memory (CONFIG_LV_USE_CUSTOM_MALLOC) ----
// LVGL makes many small allocations (objects, styles, draw tasks). With plain
// malloc they land in internal RAM, where opening and closing screens
// fragmented it (largest free block fell from 19 KB to 8 KB). Prefer PSRAM.
extern "C" {
void lv_mem_init(void) {}
void lv_mem_deinit(void) {}
lv_mem_pool_t lv_mem_add_pool(void *, size_t) { return nullptr; }
void lv_mem_remove_pool(lv_mem_pool_t) {}
void *lv_malloc_core(size_t size)
{
    return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
}
void *lv_realloc_core(void *p, size_t new_size)
{
    return heap_caps_realloc_prefer(p, new_size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
}
void lv_free_core(void *p) { heap_caps_free(p); }
void lv_mem_monitor_core(lv_mem_monitor_t *) {}
lv_result_t lv_mem_test_core(void) { return LV_RESULT_OK; }
}

// ---- touch ----

// On battery (no ground through the USB cable) the touch panel often reports
// the finger lifted for a read or two in the middle of a drag, so lists stop
// following the finger and scrolling feels slow. Treat a release that lasts
// less than kTouchHoldMs as still pressed, at the last position.
static const uint32_t kTouchHoldMs = 120;
static lv_indev_read_cb_t s_port_read;
static uint32_t s_raw_pressed, s_bridged;

static void touch_read_filtered(lv_indev_t *indev, lv_indev_data_t *data)
{
    static bool down, dragging;
    static uint32_t first_down_ms, last_down_ms;
    static lv_point_t first_point, last_point;
    s_port_read(indev, data);
    uint32_t now = lv_tick_get();
    if (data->state == LV_INDEV_STATE_PRESSED) {
        s_raw_pressed++;
        if (!down) {
            down = true;
            dragging = false;
            first_down_ms = now;
            first_point = data->point;
        }
        // Only smooth drags: a finger that has moved or stayed down a while.
        // A quick tap is let go at once, so buttons respond without delay.
        if (!dragging && (LV_ABS(data->point.x - first_point.x) > 8 || LV_ABS(data->point.y - first_point.y) > 8 ||
                          now - first_down_ms > 250))
            dragging = true;
        last_down_ms = now;
        last_point = data->point;
    } else if (down && dragging && now - last_down_ms < kTouchHoldMs) {
        s_bridged++;
        data->state = LV_INDEV_STATE_PRESSED;
        data->point = last_point;
    } else {
        down = false;
    }
}

void bsp_touch_counts(uint32_t *raw_pressed, uint32_t *bridged)
{
    *raw_pressed = s_raw_pressed;
    *bridged = s_bridged;
}

void bsp_common_attach_touch(lv_display_t *disp, lv_indev_t *indev)
{
    s_port_read = lv_indev_get_read_cb(indev);
    if (s_port_read) lv_indev_set_read_cb(indev, touch_read_filtered);
    // Read the finger and redraw every 15 ms instead of LVGL's 33 ms, so a
    // dragged slider knob keeps up with the finger. Only changed parts are
    // redrawn, so an idle screen costs nothing extra.
    if (lvgl_port_lock(0)) {
        if (lv_timer_t *t = lv_indev_get_read_timer(indev)) lv_timer_set_period(t, 15);
        if (lv_timer_t *t = lv_display_get_refr_timer(disp)) lv_timer_set_period(t, 15);
        lvgl_port_unlock();
    }
}

bool bsp_display_lock(uint32_t timeout_ms) { return lvgl_port_lock(timeout_ms); }
void bsp_display_unlock(void) { lvgl_port_unlock(); }
