// LVGL's assert handler (CONFIG_LV_ASSERT_HANDLER_INCLUDE in sdkconfig.defaults).
// LVGL's default is `while(1);`: a failed check (out of memory, a missing
// object) froze the screen for good until the clock was reset by hand.
// abort() restarts the clock instead, and the restart reason shows as a crash
// in /api/stats.
#pragma once

#include <stdlib.h>

#undef LV_ASSERT_HANDLER
#define LV_ASSERT_HANDLER abort();
