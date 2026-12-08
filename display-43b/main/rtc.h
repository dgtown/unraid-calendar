// The board's PCF85063 real-time clock (battery-backed with a CR927 cell), so
// the time is right after a restart without waiting for the next send.
#pragma once

#include <ctime>

void rtc_init();             // loads the system time from the RTC when it has one
void rtc_set(time_t utc);    // sets the system time and the RTC
bool rtc_time_valid();       // the system time has been set (by the RTC or a sender)
