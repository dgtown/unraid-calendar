// The calendar shown on the screen, built from what a phone or computer sent
// over Bluetooth (ble_link.cpp). The data structures and the JSON parsing are
// the smart alarm clock's (dgtown/smart-alarm-clock, main/calendar.h), which
// reads the same day and month shapes from the calendar app's /api/display.
#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>

#define CAL_MAX_DAYS   14
#define CAL_MAX_EVENTS 160

struct CalEvent {
    char title[84];
    char where[64];
    bool all_day;
    uint8_t day;        // index into CalAgenda::days
    time_t start, stop;
};

struct CalDay {
    char label[12];      // "Today", "Tomorrow", "Wed"
    char title[16];      // "Wed Nov 25"
    char long_title[32]; // "Wednesday, November 25"
    int year, month, mday;
    time_t begin;        // local midnight
    uint8_t first, count;  // events[first .. first+count)
    uint8_t total;         // events the sender had for the day (may be more than were kept)
};

struct CalMonth {
    bool valid;
    int year, month;     // month 1..12
    int first_weekday;   // 0 = Sunday
    int days;            // 28..31
    uint8_t counts[31];  // events per day
    char title[24];      // "November 2026"
};

struct CalAgenda {
    bool valid;
    int day_count;
    CalDay days[CAL_MAX_DAYS];
    int event_count;
    CalEvent events[CAL_MAX_EVENTS];
    CalMonth month;      // the current month
    char updated[24];    // when the sender sent it, in its words ("Tue 3:15 PM")
    time_t received;     // when it arrived here (0 = not known)
};

void calendar_init();       // allocates the PSRAM buffers, loads the saved calendar

// True once a calendar has been received (now or before a restart).
bool calendar_have_data();

// Bumped each time the agenda changes (new data, or a new day), so screens
// copy only when it changed.
uint32_t calendar_generation();
// Today and the following days; false while there is no calendar.
bool calendar_get(CalAgenda *out);
// A zeroed CalAgenda in PSRAM.
CalAgenda *calendar_alloc();

// One day or month of what was sent. False when it is outside what was sent.
bool calendar_get_day(int year, int month, int mday, CalAgenda *out);
bool calendar_get_month(int year, int month, CalMonth *out);

// The first and last day that was sent ("2026-11-14"), empty when none.
void calendar_range(char *from, size_t from_len, char *to, size_t to_len);

// Called by the Bluetooth link with a complete new calendar: lines of
// "<YYYY-MM-DD or YYYY-MM> <json>\n". Saved in flash, then shown.
bool calendar_replace(const char *data, size_t len, const char *updated, const char *from, const char *to);

// Called every few seconds: bumps the generation when the date changes.
void calendar_tick();

// ---- parsing (calendar_parse.cpp) ----
// One day object as sent ({"title":..,"long":..,"events":[..]}) appended to `out`.
bool calendar_parse_day(const char *json, int year, int month, int mday, const char *label, CalAgenda *out);
bool calendar_parse_month(const char *json, CalMonth *out);
