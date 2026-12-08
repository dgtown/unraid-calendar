#include "ui.h"

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "settings.h"

const lv_font_t *ui_font_big = &lv_font_montserrat_48;
const lv_font_t *ui_font_title = &lv_font_montserrat_42;
const lv_font_t *ui_font_text = &lv_font_montserrat_30;
const lv_font_t *ui_font_small = &lv_font_montserrat_22;

// Keeps the task watchdog fed from the LVGL task. If the screen task gets
// stuck for 10 s, the watchdog restarts the display instead of leaving a
// frozen screen (CONFIG_ESP_TASK_WDT_PANIC).
static void watchdog_tick(lv_timer_t *)
{
    static bool subscribed = false;
    if (!subscribed) {
        esp_err_t err = esp_task_wdt_add(nullptr);
        subscribed = err == ESP_OK || err == ESP_ERR_INVALID_ARG;  // INVALID_ARG: already subscribed
        if (!subscribed) {
            ESP_LOGW("ui", "screen task not watched: %s", esp_err_to_name(err));
            return;
        }
    }
    esp_task_wdt_reset();
}

void ui_format_time(char *out, int len, int hour, int minute)
{
    if (settings_get().h24) {
        lv_snprintf(out, len, "%02d:%02d", hour, minute);
    } else {
        int h = hour % 12;
        lv_snprintf(out, len, "%d:%02d %s", h == 0 ? 12 : h, minute, hour < 12 ? "AM" : "PM");
    }
}

lv_obj_t *ui_bar_button(lv_obj_t *scr, const char *text, lv_align_t align, int x, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(scr);
    lv_obj_set_size(b, UI_S(64), UI_S(44));
    lv_obj_align(b, align, x, UI_S(4));
    lv_obj_set_style_bg_color(b, UI_COLOR_PANEL, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, UI_COLOR_TEXT, 0);
    lv_obj_center(l);
    return b;
}

void ui_init(lv_display_t *disp)
{
    lv_theme_t *th = lv_theme_default_init(disp, UI_COLOR_ACCENT, lv_palette_main(LV_PALETTE_BLUE_GREY), true,
                                           ui_font_text);
    lv_display_set_theme(disp, th);
    lv_timer_create(watchdog_tick, 1000, nullptr);
    screen_calendar_show();
}

void ui_load(lv_obj_t *scr)
{
    // Screens are swapped from inside their own button callbacks, so the old
    // one is deleted after the current event has finished.
    lv_obj_t *old = lv_screen_active();
    lv_screen_load(scr);
    if (old && old != scr) lv_obj_delete_async(old);
}

lv_obj_t *ui_page_create(const char *title, const char *left_symbol, lv_event_cb_t on_left, lv_obj_t **out_scr)
{
    lv_obj_t *scr = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(scr, UI_COLOR_BG, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    ui_bar_button(scr, left_symbol, LV_ALIGN_TOP_LEFT, UI_S(6), on_left);

    lv_obj_t *t = lv_label_create(scr);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_font(t, ui_font_title, 0);
    lv_obj_set_style_text_color(t, UI_COLOR_TEXT, 0);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, UI_S(10));

    lv_obj_t *content = lv_obj_create(scr);
    lv_obj_set_size(content, lv_pct(100), UI_SCREEN_H - UI_S(52));
    lv_obj_align(content, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_pad_all(content, UI_S(8), 0);
    lv_obj_set_style_pad_row(content, UI_S(8), 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);

    if (out_scr) *out_scr = scr;
    return content;
}

lv_obj_t *ui_row_create(lv_obj_t *parent, const char *caption)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, lv_pct(100), UI_S(60));
    lv_obj_set_style_bg_color(row, UI_COLOR_PANEL, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_radius(row, UI_S(10), 0);
    lv_obj_set_style_pad_hor(row, UI_S(14), 0);
    lv_obj_set_style_pad_ver(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *l = lv_label_create(row);
    lv_label_set_text(l, caption);
    lv_obj_set_style_text_color(l, UI_COLOR_TEXT, 0);
    return row;
}

static void timer_owner_deleted(lv_event_t *e)
{
    lv_timer_delete(static_cast<lv_timer_t *>(lv_event_get_user_data(e)));
}

lv_timer_t *ui_screen_timer(lv_obj_t *scr, lv_timer_cb_t cb, uint32_t period_ms)
{
    lv_timer_t *t = lv_timer_create(cb, period_ms, nullptr);
    lv_obj_add_event_cb(scr, timer_owner_deleted, LV_EVENT_DELETE, t);
    return t;
}
