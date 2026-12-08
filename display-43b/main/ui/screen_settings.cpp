// Settings: Bluetooth status, which sender is accepted, 12/24-hour times and
// turning the picture upside down.
#include <cstdio>
#include <ctime>

#include "ble_link.h"
#include "bsp.h"
#include "calendar.h"
#include "esp_app_desc.h"
#include "settings.h"
#include "ui.h"

static lv_obj_t *s_status, *s_data;

static void on_back(lv_event_t *) { screen_calendar_show(); }

static void refresh(lv_timer_t *)
{
    const char *state = "Off";
    switch (ble_link_state()) {
        case BleState::Off: state = "Off"; break;
        case BleState::Waiting: state = "Waiting for a sender"; break;
        case BleState::Connected: state = "Connected"; break;
        case BleState::Receiving: state = "Receiving..."; break;
    }
    char msg[96], buf[200];
    bool err = false;
    ble_link_message(msg, sizeof(msg), &err);
    snprintf(buf, sizeof(buf), "\"%s\": %s%s%s", BLE_NAME, state, msg[0] ? "\n" : "", msg);
    lv_label_set_text(s_status, buf);

    char from[12], to[12];
    calendar_range(from, sizeof(from), to, sizeof(to));
    if (from[0]) snprintf(buf, sizeof(buf), "Calendar received: %s to %s", from, to);
    else snprintf(buf, sizeof(buf), "No calendar received yet");
    lv_label_set_text(s_data, buf);
}

static void on_forget(lv_event_t *)
{
    ble_link_forget_sender();
    refresh(nullptr);
}

static void on_h24(lv_event_t *e)
{
    Settings st = settings_get();
    st.h24 = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    settings_save(st);
}

static void on_flip(lv_event_t *e)
{
    Settings st = settings_get();
    st.flip = lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    settings_save(st);
    bsp_display_flip(st.flip);
}

static lv_obj_t *add_switch(lv_obj_t *content, const char *caption, bool on, lv_event_cb_t cb)
{
    lv_obj_t *row = ui_row_create(content, caption);
    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, UI_S(56), UI_S(30));
    if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, nullptr);
    return sw;
}

static lv_obj_t *add_note(lv_obj_t *content)
{
    lv_obj_t *l = lv_label_create(content);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(l, ui_font_small, 0);
    lv_obj_set_style_text_color(l, UI_COLOR_MUTED, 0);
    return l;
}

void screen_settings_show()
{
    lv_obj_t *scr;
    lv_obj_t *content = ui_page_create("Settings", LV_SYMBOL_LEFT, on_back, &scr);
    const Settings &st = settings_get();

    lv_obj_t *bt = lv_label_create(content);
    lv_label_set_text(bt, LV_SYMBOL_BLUETOOTH "  Bluetooth");
    lv_obj_set_style_text_color(bt, UI_COLOR_ACCENT, 0);
    s_status = add_note(content);
    lv_obj_set_style_text_color(s_status, UI_COLOR_TEXT, 0);
    s_data = add_note(content);

    lv_obj_t *row = ui_row_create(content, st.phone_key[0] ? "Accepting one phone or computer" : "Accepting the next sender");
    lv_obj_t *b = lv_button_create(row);
    lv_obj_add_event_cb(b, on_forget, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *bl = lv_label_create(b);
    lv_obj_set_style_text_font(bl, ui_font_small, 0);
    lv_label_set_text(bl, "Let a different one send");
    lv_obj_t *n = add_note(content);
    lv_label_set_text(n, "The first phone or computer to send is remembered and others are turned away. "
                         "Press the button above before sending from a different one.");

    add_switch(content, "24-hour times", st.h24, on_h24);
    add_switch(content, "Turn the screen upside down", st.flip, on_flip);

    lv_obj_t *about = add_note(content);
    char buf[96];
    snprintf(buf, sizeof(buf), "%s, firmware %s", BSP_BOARD_NAME, esp_app_get_description()->version);
    lv_label_set_text(about, buf);

    refresh(nullptr);
    ui_screen_timer(scr, refresh, 1000);
    ui_load(scr);
}
