// Settings kept in flash (NVS).
#pragma once

#include <cstdint>

struct Settings {
    bool h24;            // 24-hour times
    bool flip;           // picture turned 180 degrees
    int32_t utc_offset;  // seconds east of UTC, from the last sender
    char phone_key[40];  // the sender this display listens to ("" = the next one to send)
};

void settings_init();
const Settings &settings_get();
void settings_save(const Settings &s);

// The local time zone as a fixed offset (what the sender's clock said).
void settings_apply_timezone(int32_t utc_offset);
