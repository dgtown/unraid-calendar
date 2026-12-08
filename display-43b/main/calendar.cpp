// The received calendar: kept in PSRAM as lines of "<key> <json>\n" (key is
// "2026-11-21" for a day, "2026-11" for a month, as the CYD's cyd-ble build
// stores it) and saved in the "calendar" flash partition so it survives a
// restart.
#include "calendar.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "calendar";

#define CAL_MAGIC 0x43414C31u  // "CAL1"
#define CAL_MAX_INDEX 160

struct SavedHeader {
    uint32_t magic;
    uint32_t len;
    uint32_t crc;
    int64_t received;
    char updated[24];
    char from[12], to[12];
};

struct IndexEntry {
    char key[12];
    uint32_t pos, len;  // the JSON after "<key> "
};

static SemaphoreHandle_t s_lock;
static char *s_data;  // PSRAM
static size_t s_len;
static IndexEntry *s_index;
static int s_index_count;
static SavedHeader s_meta;
static std::atomic<uint32_t> s_generation{1};
static int s_today_key = -1;
static const esp_partition_t *s_part;

static void build_index()
{
    s_index_count = 0;
    size_t i = 0;
    while (i < s_len && s_index_count < CAL_MAX_INDEX) {
        const char *line = s_data + i;
        const char *nl = (const char *)memchr(line, '\n', s_len - i);
        size_t line_len = nl ? (size_t)(nl - line) : s_len - i;
        const char *sp = (const char *)memchr(line, ' ', line_len);
        if (sp && sp - line < (int)sizeof(IndexEntry::key)) {
            IndexEntry &e = s_index[s_index_count++];
            memcpy(e.key, line, sp - line);
            e.key[sp - line] = 0;
            e.pos = (uint32_t)(sp + 1 - s_data);
            e.len = (uint32_t)(line_len - (sp + 1 - line));
        }
        i += line_len + 1;
    }
}

// The JSON for `key`, copied into a fresh buffer (caller frees), or nullptr.
static char *lookup(const char *key)
{
    for (int i = 0; i < s_index_count; i++) {
        if (strcmp(s_index[i].key, key) == 0) {
            char *out = (char *)heap_caps_malloc(s_index[i].len + 1, MALLOC_CAP_SPIRAM);
            if (!out) return nullptr;
            memcpy(out, s_data + s_index[i].pos, s_index[i].len);
            out[s_index[i].len] = 0;
            return out;
        }
    }
    return nullptr;
}

static void load_saved()
{
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "calendar");
    if (!s_part) {
        ESP_LOGE(TAG, "no \"calendar\" partition: the calendar will not survive a restart");
        return;
    }
    SavedHeader h;
    if (esp_partition_read(s_part, 0, &h, sizeof(h)) != ESP_OK || h.magic != CAL_MAGIC ||
        h.len > s_part->size - sizeof(h))
        return;
    if (esp_partition_read(s_part, sizeof(h), s_data, h.len) != ESP_OK) return;
    if (esp_rom_crc32_le(0, (const uint8_t *)s_data, h.len) != h.crc) {
        ESP_LOGW(TAG, "saved calendar is damaged, ignoring it");
        return;
    }
    s_len = h.len;
    s_meta = h;
    build_index();
    ESP_LOGI(TAG, "loaded the saved calendar: %u bytes, %s to %s", (unsigned)s_len, h.from, h.to);
}

void calendar_init()
{
    s_lock = xSemaphoreCreateMutex();
    s_data = (char *)heap_caps_malloc(256 * 1024, MALLOC_CAP_SPIRAM);
    s_index = (IndexEntry *)heap_caps_calloc(CAL_MAX_INDEX, sizeof(IndexEntry), MALLOC_CAP_SPIRAM);
    if (!s_data || !s_index) {
        ESP_LOGE(TAG, "out of memory");
        return;
    }
    load_saved();
}

bool calendar_have_data() { return s_len > 0; }

uint32_t calendar_generation() { return s_generation.load(); }

CalAgenda *calendar_alloc()
{
    return (CalAgenda *)heap_caps_calloc(1, sizeof(CalAgenda), MALLOC_CAP_SPIRAM);
}

static void ymd_of(time_t t, int *y, int *m, int *d)
{
    struct tm tm;
    localtime_r(&t, &tm);
    *y = tm.tm_year + 1900;
    *m = tm.tm_mon + 1;
    *d = tm.tm_mday;
}

static time_t midnight(int y, int m, int d, int add)
{
    struct tm tm = {};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d + add;
    tm.tm_isdst = -1;
    return mktime(&tm);
}

static void add_day(int y, int m, int d, const char *label, CalAgenda *out)
{
    char key[12];
    snprintf(key, sizeof(key), "%04d-%02d-%02d", y, m, d);
    char *json = lookup(key);
    calendar_parse_day(json, y, m, d, label, out);
    free(json);
}

bool calendar_get(CalAgenda *out)
{
    if (!s_data) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    out->valid = false;
    out->day_count = out->event_count = 0;
    if (s_len) {
        int y, m, d;
        ymd_of(time(nullptr), &y, &m, &d);
        static const char *wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        for (int i = 0; i < CAL_MAX_DAYS; i++) {
            time_t t = midnight(y, m, d, i) + 12 * 3600;
            int dy, dm, dd;
            ymd_of(t, &dy, &dm, &dd);
            struct tm tm;
            localtime_r(&t, &tm);
            add_day(dy, dm, dd, i == 0 ? "Today" : i == 1 ? "Tomorrow" : wd[tm.tm_wday], out);
        }
        char key[8];
        snprintf(key, sizeof(key), "%04d-%02d", y, m);
        char *json = lookup(key);
        if (!json || !calendar_parse_month(json, &out->month)) memset(&out->month, 0, sizeof(out->month));
        free(json);
        snprintf(out->updated, sizeof(out->updated), "%s", s_meta.updated);
        out->received = (time_t)s_meta.received;
        out->valid = out->day_count > 0;
    }
    xSemaphoreGive(s_lock);
    return out->valid;
}

bool calendar_get_day(int year, int month, int mday, CalAgenda *out)
{
    out->valid = false;
    out->day_count = out->event_count = 0;
    if (!s_data) return false;
    char key[12];
    snprintf(key, sizeof(key), "%04d-%02d-%02d", year, month, mday);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    char *json = lookup(key);
    xSemaphoreGive(s_lock);
    calendar_parse_day(json, year, month, mday, nullptr, out);
    out->valid = json != nullptr;
    free(json);
    return out->valid;
}

bool calendar_get_month(int year, int month, CalMonth *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_data) return false;
    char key[8];
    snprintf(key, sizeof(key), "%04d-%02d", year, month);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    char *json = lookup(key);
    xSemaphoreGive(s_lock);
    bool ok = json && calendar_parse_month(json, out);
    free(json);
    return ok;
}

void calendar_range(char *from, size_t from_len, char *to, size_t to_len)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(from, from_len, "%s", s_len ? s_meta.from : "");
    snprintf(to, to_len, "%s", s_len ? s_meta.to : "");
    xSemaphoreGive(s_lock);
}

bool calendar_replace(const char *data, size_t len, const char *updated, const char *from, const char *to)
{
    if (!s_data || len > 256 * 1024 - 1) return false;
    SavedHeader h = {};
    h.magic = CAL_MAGIC;
    h.len = (uint32_t)len;
    h.crc = esp_rom_crc32_le(0, (const uint8_t *)data, len);
    h.received = (int64_t)time(nullptr);
    snprintf(h.updated, sizeof(h.updated), "%s", updated ? updated : "");
    snprintf(h.from, sizeof(h.from), "%s", from ? from : "");
    snprintf(h.to, sizeof(h.to), "%s", to ? to : "");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_data, data, len);
    s_len = len;
    s_meta = h;
    build_index();
    xSemaphoreGive(s_lock);
    s_generation++;

    bool saved = false;
    if (s_part && sizeof(h) + len <= s_part->size) {
        size_t erase = (sizeof(h) + len + 4095) & ~(size_t)4095;
        saved = esp_partition_erase_range(s_part, 0, erase) == ESP_OK &&
                esp_partition_write(s_part, sizeof(h), data, len) == ESP_OK &&
                esp_partition_write(s_part, 0, &h, sizeof(h)) == ESP_OK;  // header last: a cut-off write is ignored
    }
    if (!saved) ESP_LOGW(TAG, "calendar shown but not saved in flash");
    ESP_LOGI(TAG, "new calendar: %u bytes, %s to %s", (unsigned)len, h.from, h.to);
    return true;
}

void calendar_tick()
{
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    int key = tm.tm_year * 400 + tm.tm_yday;
    if (s_today_key != key) {
        if (s_today_key >= 0) s_generation++;
        s_today_key = key;
    }
}
