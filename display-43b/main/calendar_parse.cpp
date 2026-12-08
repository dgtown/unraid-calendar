// Parsing of the day and month JSON the sender (phone page or Python app)
// sends: the same shapes as the calendar app's /api/display. Adapted from the
// smart alarm clock's calendar_parse.cpp. Free of ESP-IDF calls.
#include <cstdio>
#include <cstring>

#include "calendar.h"
#include "cJSON.h"

static void copy_str(const cJSON *obj, const char *key, char *out, size_t len)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    snprintf(out, len, "%s", cJSON_IsString(v) && v->valuestring ? v->valuestring : "");
}

static double num(const cJSON *obj, const char *key, double fallback = 0)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(v) ? v->valuedouble : fallback;
}

static bool parse_month_obj(const cJSON *jm, CalMonth *m)
{
    memset(m, 0, sizeof(*m));
    if (!cJSON_IsObject(jm)) return false;
    copy_str(jm, "title", m->title, sizeof(m->title));
    m->year = (int)num(jm, "year");
    m->month = (int)num(jm, "month");
    m->first_weekday = (int)num(jm, "firstWeekday");
    m->days = (int)num(jm, "days");
    const cJSON *counts = cJSON_GetObjectItemCaseSensitive(jm, "counts");
    int i = 0;
    const cJSON *c;
    cJSON_ArrayForEach(c, counts)
    {
        if (i >= 31) break;
        int n = cJSON_IsNumber(c) ? c->valueint : 0;
        m->counts[i++] = (uint8_t)(n < 0 ? 0 : n > 255 ? 255 : n);
    }
    m->valid = m->year > 1970 && m->month >= 1 && m->month <= 12 && m->days >= 28 && m->days <= 31 &&
               m->first_weekday >= 0 && m->first_weekday <= 6;
    return m->valid;
}

bool calendar_parse_month(const char *json, CalMonth *out)
{
    cJSON *root = cJSON_Parse(json);
    bool ok = parse_month_obj(root, out);
    cJSON_Delete(root);
    return ok;
}

bool calendar_parse_day(const char *json, int year, int month, int mday, const char *label, CalAgenda *out)
{
    if (out->day_count >= CAL_MAX_DAYS) return false;
    CalDay &d = out->days[out->day_count];
    memset(&d, 0, sizeof(d));
    d.year = year;
    d.month = month;
    d.mday = mday;
    snprintf(d.label, sizeof(d.label), "%s", label ? label : "");
    struct tm tm = {};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = mday;
    tm.tm_isdst = -1;
    d.begin = mktime(&tm);
    d.first = (uint8_t)(out->event_count > 255 ? 255 : out->event_count);

    cJSON *root = json ? cJSON_Parse(json) : nullptr;
    if (root) {
        copy_str(root, "title", d.title, sizeof(d.title));
        copy_str(root, "long", d.long_title, sizeof(d.long_title));
        const cJSON *je;
        cJSON_ArrayForEach(je, cJSON_GetObjectItemCaseSensitive(root, "events"))
        {
            if (d.total < 255) d.total++;
            if (out->event_count >= CAL_MAX_EVENTS || d.count >= 255) continue;
            CalEvent &e = out->events[out->event_count++];
            memset(&e, 0, sizeof(e));
            copy_str(je, "title", e.title, sizeof(e.title));
            copy_str(je, "where", e.where, sizeof(e.where));
            e.all_day = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(je, "allDay"));
            e.start = (time_t)num(je, "start");
            e.stop = (time_t)num(je, "stop");
            e.day = (uint8_t)out->day_count;
            d.count++;
        }
        cJSON_Delete(root);
    }
    if (!d.title[0]) {  // a day that was not sent: name it here
        static const char *wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        static const char *mo[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        struct tm lt;
        localtime_r(&d.begin, &lt);
        snprintf(d.title, sizeof(d.title), "%s %s %d", wd[lt.tm_wday], mo[lt.tm_mon], lt.tm_mday);
    }
    if (!d.label[0]) {
        strncpy(d.label, d.title, sizeof(d.label) - 1);
        d.label[sizeof(d.label) - 1] = 0;
    }
    out->day_count++;
    return root != nullptr;
}
