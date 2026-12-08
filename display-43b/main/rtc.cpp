// PCF85063 code from the smart alarm clock (main/timekeeper.cpp).
#include "rtc.h"

#include <sys/time.h>

#include <cstdint>

#include "bsp.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char *TAG = "rtc";

#define PCF85063_ADDR 0x51
#define REG_SECONDS   0x04  // bit 7 = oscillator-stopped flag
static const time_t kValidAfter = 1735689600;  // 2025-01-01, anything earlier means "not set"

static i2c_master_dev_handle_t s_rtc;

static uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static uint8_t bin2bcd(uint8_t v) { return ((v / 10) << 4) | (v % 10); }

static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

// The RTC stores UTC.
static bool rtc_read(time_t *out)
{
    if (!s_rtc) return false;
    uint8_t reg = REG_SECONDS, d[7];
    if (i2c_master_transmit_receive(s_rtc, &reg, 1, d, sizeof(d), 100) != ESP_OK) return false;
    if (d[0] & 0x80) return false;  // oscillator stopped: time is not trustworthy
    int sec = bcd2bin(d[0] & 0x7F), min = bcd2bin(d[1] & 0x7F), hour = bcd2bin(d[2] & 0x3F);
    int day = bcd2bin(d[3] & 0x3F), mon = bcd2bin(d[5] & 0x1F), year = 2000 + bcd2bin(d[6]);
    if (mon < 1 || mon > 12 || day < 1 || day > 31 || hour > 23 || min > 59 || sec > 59) return false;
    *out = (time_t)(days_from_civil(year, mon, day) * 86400 + hour * 3600 + min * 60 + sec);
    return true;
}

static void rtc_write(time_t t)
{
    if (!s_rtc) return;
    struct tm tm;
    gmtime_r(&t, &tm);
    uint8_t d[8] = {
        REG_SECONDS,
        bin2bcd(tm.tm_sec),  // also clears the oscillator-stopped flag
        bin2bcd(tm.tm_min),
        bin2bcd(tm.tm_hour),
        bin2bcd(tm.tm_mday),
        (uint8_t)tm.tm_wday,
        bin2bcd(tm.tm_mon + 1),
        bin2bcd(tm.tm_year % 100),
    };
    if (i2c_master_transmit(s_rtc, d, sizeof(d), 100) != ESP_OK) ESP_LOGW(TAG, "RTC write failed");
}

void rtc_init()
{
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = PCF85063_ADDR;
    cfg.scl_speed_hz = 100 * 1000;
    if (i2c_master_bus_add_device(bsp_i2c_bus(), &cfg, &s_rtc) != ESP_OK) {
        ESP_LOGW(TAG, "RTC not available");
        s_rtc = nullptr;
        return;
    }
    time_t t;
    if (rtc_read(&t) && t > kValidAfter) {
        struct timeval tv = {t, 0};
        settimeofday(&tv, nullptr);
        ESP_LOGI(TAG, "time loaded from RTC");
    } else {
        ESP_LOGW(TAG, "RTC has no valid time yet");
    }
}

void rtc_set(time_t utc)
{
    struct timeval tv = {utc, 0};
    settimeofday(&tv, nullptr);
    rtc_write(utc);
}

bool rtc_time_valid() { return time(nullptr) > kValidAfter; }
