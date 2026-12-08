#include "settings.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "nvs.h"

static Settings s_settings;

void settings_apply_timezone(int32_t off)
{
    // POSIX TZ counts hours west of UTC: 5 hours behind UTC is "UTC+05:00".
    int32_t a = off < 0 ? -off : off;
    char tz[24];
    snprintf(tz, sizeof(tz), "UTC%c%02d:%02d", off > 0 ? '-' : '+', (int)(a / 3600), (int)(a % 3600 / 60));
    setenv("TZ", tz, 1);
    tzset();
}

void settings_init()
{
    memset(&s_settings, 0, sizeof(s_settings));
    nvs_handle_t h;
    if (nvs_open("cal", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "h24", &v) == ESP_OK) s_settings.h24 = v;
        if (nvs_get_u8(h, "flip", &v) == ESP_OK) s_settings.flip = v;
        nvs_get_i32(h, "off", &s_settings.utc_offset);
        size_t len = sizeof(s_settings.phone_key);
        if (nvs_get_str(h, "key", s_settings.phone_key, &len) != ESP_OK) s_settings.phone_key[0] = 0;
        nvs_close(h);
    }
    settings_apply_timezone(s_settings.utc_offset);
}

const Settings &settings_get() { return s_settings; }

void settings_save(const Settings &s)
{
    s_settings = s;
    nvs_handle_t h;
    if (nvs_open("cal", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "h24", s.h24);
    nvs_set_u8(h, "flip", s.flip);
    nvs_set_i32(h, "off", s.utc_offset);
    nvs_set_str(h, "key", s.phone_key);
    nvs_commit(h);
    nvs_close(h);
}
