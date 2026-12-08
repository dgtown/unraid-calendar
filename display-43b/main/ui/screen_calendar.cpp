// The calendar, from the smart alarm clock's calendar page (dgtown/smart-alarm-clock,
// main/ui/screen_calendar.cpp), which was itself ported from the Cheap Yellow
// Display calendar (display/). Here it is the home screen, and its data is what
// a phone or computer sent over Bluetooth (ble_link.cpp):
//   - List: today and the coming days, the event that is on now highlighted
//   - Month: a grid with a dot per event (up to three); tap a day to see it
//   - Day: one day's events; arrows (or a swipe) for the previous / next day
// Like the weather page, the list and the grid are drawn in draw callbacks
// over data kept in PSRAM, so the page needs only a handful of LVGL objects.
#include <cstdio>
#include <cstring>
#include <ctime>

#include "ble_link.h"
#include "calendar.h"
#include "esp_heap_caps.h"
#include "rtc.h"
#include "settings.h"
#include "ui.h"

#define DAY_ROW_H   UI_S(34)
#define EVENT_H     UI_S(36)
#define LINE2_H     UI_S(20)
#define TIME_W      UI_S(108)
#define WEEKDAY_H   UI_S(24)
#define MAX_ROWS    (CAL_MAX_EVENTS + 2 * CAL_MAX_DAYS)

// A title or second line too long for its row scrolls sideways like a ticker,
// as on the CYD calendar: it waits, then slides left and wraps around.
// Only the strip of text that moved is redrawn, so it costs very little.
#define MARQUEE_GAP      UI_S(40)    // pixels between the end of the text and its repeat
#define MARQUEE_PAUSE_MS 2500  // still time before each pass
#define MARQUEE_SPEED    UI_S(40)   // pixels per second
#define MARQUEE_TICK_MS  40

static const lv_color_t kTime = lv_color_hex(0x78BEFF);
static const lv_color_t kAllDay = lv_color_hex(0x78DC96);
static const lv_color_t kNowBg = lv_color_hex(0x263450);
static const lv_color_t kLine = lv_color_hex(0x2C2C35);

enum class View { List, Month, Day };
enum class RowType : uint8_t { Day, Event, Empty, Note };

struct Row {
    RowType type;
    bool now;
    int16_t h;
    lv_color_t time_color;
    char time[12];
    char line1[96];   // title (or the day name)
    char line2[112];  // "until 3:00 PM, Room 2" (or the day's date)
    int16_t w1, w2;      // event rows: full text width when it scrolls, else 0
    int16_t off1, off2;  // current scroll offsets
};

struct State {
    View view;
    CalAgenda *agenda;   // copy of the latest agenda
    CalAgenda *day;      // the day shown in the Day view
    uint32_t generation;
    CalMonth month;      // the month shown in the Month view
    int month_y, month_m;
    int day_y, day_m, day_d;
    bool waiting;        // a month or day is being fetched
    int row_count;
    Row *rows;           // PSRAM
    int minute_key;
    uint32_t text_sig;       // the rows' text, so a minute refresh doesn't restart the scrolling
    uint32_t marquee_start;  // lv_tick when the scrolling cycle began
    unsigned msg_seq;        // the last Bluetooth message shown
    char msg[96];            // shown in the footer for a while
    bool msg_error;
    uint32_t msg_until;
};

static State s;
static lv_obj_t *s_title, *s_content, *s_drawn, *s_footer, *s_prev, *s_next, *s_toggle_label;

static const char *kMonthNames[] = {"January", "February", "March", "April", "May", "June", "July",
                                    "August", "September", "October", "November", "December"};
static const char *kShortDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *kShortMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                     "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static void show();

// ---- helpers ----

static void text(lv_layer_t *layer, int x1, int y1, int x2, const char *str, const lv_font_t *font, lv_color_t c,
                 lv_text_align_t align = LV_TEXT_ALIGN_LEFT)
{
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = str;
    d.text_local = 1;
    d.font = font;
    d.color = c;
    d.align = align;
    lv_area_t a = {x1, y1, x2, y1 + lv_font_get_line_height(font)};
    lv_draw_label(layer, &d, &a);
}

static void rect(lv_layer_t *layer, int x1, int y1, int x2, int y2, lv_color_t c, int radius = 0)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = c;
    d.radius = radius;
    lv_area_t a = {x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

// Width of the first `n` bytes of `str`. The calendar app sends plain ASCII.
// (lv_text_get_width is not public in every LVGL 9 release the registry serves.)
static int text_width(const char *str, size_t n, const lv_font_t *font)
{
    int w = 0;
    for (size_t i = 0; i < n && str[i]; i++) {
        uint32_t next = i + 1 < n ? (uint8_t)str[i + 1] : 0;
        w += lv_font_get_glyph_width(font, (uint8_t)str[i], next);
    }
    return w;
}

static void fmt_time(char *out, int len, time_t t)
{
    struct tm tm;
    localtime_r(&t, &tm);
    ui_format_time(out, len, tm.tm_hour, tm.tm_min);
}

// Local midnight of y-m-d plus `add` days (normalised by mktime).
static time_t midnight(int y, int m, int d, int add = 0)
{
    struct tm tm = {};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d + add;
    tm.tm_isdst = -1;
    return mktime(&tm);
}

static void ymd_of(time_t t, int *y, int *m, int *d)
{
    struct tm tm;
    localtime_r(&t, &tm);
    *y = tm.tm_year + 1900;
    *m = tm.tm_mon + 1;
    *d = tm.tm_mday;
}

// ---- list rows (List and Day views) ----

static int content_w() { return lv_obj_get_content_width(s_content); }

static void add_row(const Row &r)
{
    if (s.row_count < MAX_ROWS) s.rows[s.row_count++] = r;
}

static void build_rows(const CalAgenda *a, bool hide_past)
{
    s.row_count = 0;
    if (!a || !a->valid) return;
    time_t now = time(nullptr);
    int w = content_w(), title_w = w - TIME_W - UI_S(12);
    bool any = false;
    for (int di = 0; di < a->day_count; di++) {
        const CalDay &d = a->days[di];
        time_t end = midnight(d.year, d.month, d.mday, 1);
        int shown = 0, start_row = s.row_count;
        Row r = {};
        r.type = RowType::Day;
        r.h = DAY_ROW_H;
        // "Today  Wed Nov 25"; later days just "Wed Nov 25"
        bool named = strncmp(d.title, d.label, strlen(d.label)) != 0;
        snprintf(r.line1, sizeof(r.line1), "%s", named ? d.label : d.title);
        snprintf(r.line2, sizeof(r.line2), "%s", named ? d.title : "");
        add_row(r);
        for (int i = d.first; i < d.first + d.count; i++) {
            const CalEvent &e = a->events[i];
            if (hide_past && di == 0 && !e.all_day && e.stop <= now) continue;  // already over today
            Row er = {};
            er.type = RowType::Event;
            er.now = !e.all_day && e.start <= now && now < e.stop;
            er.time_color = e.all_day ? kAllDay : kTime;
            if (e.all_day) snprintf(er.time, sizeof(er.time), "All day");
            else if (e.start < d.begin) snprintf(er.time, sizeof(er.time), "cont.");
            else fmt_time(er.time, sizeof(er.time), e.start);
            snprintf(er.line1, sizeof(er.line1), "%s", e.title[0] ? e.title : "(no title)");
            int w1 = text_width(er.line1, strlen(er.line1), ui_font_text);
            er.w1 = w1 > title_w ? w1 : 0;
            char second[160] = "";
            int n = 0;
            if (!e.all_day && e.stop <= end) {
                char t[16];
                fmt_time(t, sizeof(t), e.stop);
                n = snprintf(second, sizeof(second), "%s %s", er.now ? "until" : "to", t);
            }
            if (e.where[0]) snprintf(second + n, sizeof(second) - n, "%s%s", n ? ",  " : "", e.where);
            snprintf(er.line2, sizeof(er.line2), "%s", second);
            int w2 = text_width(er.line2, strlen(er.line2), ui_font_small);
            er.w2 = w2 > title_w ? w2 : 0;
            er.h = EVENT_H + (er.line2[0] ? LINE2_H : 0);
            add_row(er);
            shown++;
        }
        if (d.total > d.count) {
            Row nr = {};
            nr.type = RowType::Note;
            nr.h = UI_S(26);
            snprintf(nr.line1, sizeof(nr.line1), "and %d more", d.total - d.count);
            add_row(nr);
        }
        if (shown == 0 && d.total <= d.count) {
            if (di != 0 && a->day_count > 1) {  // skip empty days in the list, but always show today
                s.row_count = start_row;
                continue;
            }
            Row nr = {};
            nr.type = RowType::Empty;
            nr.h = EVENT_H;
            snprintf(nr.line1, sizeof(nr.line1), "%s", d.count ? "Nothing else today" : "Nothing scheduled");
            add_row(nr);
        } else {
            any = true;
        }
    }
    if (hide_past && !any && a->day_count > 1) {
        Row nr = {};
        nr.type = RowType::Note;
        nr.h = UI_S(40);
        snprintf(nr.line1, sizeof(nr.line1), "Nothing else in the next %d days", a->day_count);
        add_row(nr);
    }
}

static int title_w() { return content_w() - TIME_W - UI_S(12); }

// Draw `str` in the column x1..x1+title_w, shifted left by `off` (with its
// repeat following), clipped to the column.
static void marquee_text(lv_layer_t *layer, int x1, int y, const char *str, int w, int off, const lv_font_t *font,
                         lv_color_t c)
{
    if (!w) {
        text(layer, x1, y, x1 + title_w(), str, font, c);
        return;
    }
    // Clip to the column (and to what LVGL is redrawing). The area helpers'
    // names differ between LVGL 9 releases, so intersect by hand.
    lv_area_t saved = layer->_clip_area;
    lv_area_t clip = {LV_MAX(x1, saved.x1), LV_MAX(y, saved.y1), LV_MIN(x1 + title_w(), saved.x2),
                      LV_MIN(y + lv_font_get_line_height(font), saved.y2)};
    if (clip.x1 > clip.x2 || clip.y1 > clip.y2) return;
    layer->_clip_area = clip;
    text(layer, x1 - off, y, x1 - off + w + UI_S(8), str, font, c);
    if (off > 0) {
        int x = x1 - off + w + MARQUEE_GAP;
        text(layer, x, y, x + w + UI_S(8), str, font, c);
    }
    layer->_clip_area = saved;
}

static int marquee_offset(int w)
{
    uint32_t travel = w + MARQUEE_GAP;
    uint32_t cycle = MARQUEE_PAUSE_MS + travel * 1000 / MARQUEE_SPEED;
    uint32_t t = lv_tick_elaps(s.marquee_start) % cycle;
    if (t < MARQUEE_PAUSE_MS) return 0;
    uint32_t off = (t - MARQUEE_PAUSE_MS) * MARQUEE_SPEED / 1000;
    return off >= travel ? 0 : (int)off;
}

// Move the scrolling lines along; invalidate only the strips that moved
// (LVGL ignores the ones scrolled out of view).
static void marquee_tick(lv_timer_t *)
{
    if (s.view == View::Month || !s_drawn) return;
    lv_area_t a;
    lv_obj_get_coords(s_drawn, &a);
    int x1 = a.x1 + TIME_W + UI_S(6), y = a.y1;
    for (int i = 0; i < s.row_count; i++) {
        Row &r = s.rows[i];
        if (r.w1) {
            int off = marquee_offset(r.w1);
            if (off != r.off1) {
                r.off1 = off;
                lv_area_t s1 = {x1, y + UI_S(8), x1 + title_w(), y + UI_S(8) + lv_font_get_line_height(ui_font_text)};
                lv_obj_invalidate_area(s_drawn, &s1);
            }
        }
        if (r.w2) {
            int off = marquee_offset(r.w2);
            if (off != r.off2) {
                r.off2 = off;
                lv_area_t s2 = {x1, y + UI_S(34), x1 + title_w(), y + UI_S(34) + lv_font_get_line_height(ui_font_small)};
                lv_obj_invalidate_area(s_drawn, &s2);
            }
        }
        y += r.h;
    }
}

static void draw_list(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    int y = a.y1;
    for (int i = 0; i < s.row_count; i++) {
        const Row &r = s.rows[i];
        int y2 = y + r.h - 1;
        if (y2 < layer->_clip_area.y1 || y > layer->_clip_area.y2) {  // scrolled out of view
            y += r.h;
            continue;
        }
        switch (r.type) {
            case RowType::Day: {
                text(layer, a.x1 + UI_S(6), y + UI_S(6), a.x2, r.line1, ui_font_text, UI_COLOR_ACCENT);
                int w = text_width(r.line1, strlen(r.line1), ui_font_text);
                if (r.line2[0]) text(layer, a.x1 + UI_S(6) + w + UI_S(12), y + UI_S(10), a.x2, r.line2, ui_font_small, UI_COLOR_MUTED);
                rect(layer, a.x1 + UI_S(4), y2 - 1, a.x2 - UI_S(4), y2 - 1, kLine);
                break;
            }
            case RowType::Event:
                if (r.now) {
                    rect(layer, a.x1, y + UI_S(2), a.x2, y2 - UI_S(2), kNowBg, UI_S(6));
                    rect(layer, a.x1, y + UI_S(2), a.x1 + UI_S(3), y2 - UI_S(2), UI_COLOR_ACCENT);
                }
                text(layer, a.x1 + UI_S(10), y + UI_S(8), a.x1 + TIME_W, r.time, ui_font_text, r.time_color);
                marquee_text(layer, a.x1 + TIME_W + UI_S(6), y + UI_S(8), r.line1, r.w1, r.off1, ui_font_text, UI_COLOR_TEXT);
                if (r.line2[0])
                    marquee_text(layer, a.x1 + TIME_W + UI_S(6), y + UI_S(34), r.line2, r.w2, r.off2, ui_font_small,
                                 UI_COLOR_MUTED);
                break;
            case RowType::Empty:
                text(layer, a.x1 + TIME_W + UI_S(6), y + UI_S(8), a.x2, r.line1, ui_font_text, UI_COLOR_MUTED);
                break;
            case RowType::Note:
                text(layer, a.x1, y + UI_S(6), a.x2, r.line1, ui_font_small, UI_COLOR_MUTED,
                     r.h > UI_S(30) ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT);
                break;
        }
        y += r.h;
    }
}

// ---- month grid ----

static int month_rows() { return (s.month.first_weekday + s.month.days + 6) / 7; }

static void draw_month(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    if (!s.month.valid) return;
    int w = a.x2 - a.x1 + 1, top = a.y1 + WEEKDAY_H;
    int rows = month_rows(), ch = (a.y2 - top + 1) / rows;
    for (int c = 0; c < 7; c++) {
        int x1 = a.x1 + c * w / 7, x2 = a.x1 + (c + 1) * w / 7 - 1;
        text(layer, x1, a.y1 + UI_S(2), x2, kShortDays[c], ui_font_small, c == 0 || c == 6 ? UI_COLOR_ACCENT : UI_COLOR_MUTED,
             LV_TEXT_ALIGN_CENTER);
    }
    for (int r = 0; r < rows; r++) rect(layer, a.x1 + UI_S(2), top + r * ch, a.x2 - UI_S(2), top + r * ch, kLine);

    time_t now = time(nullptr);
    int ty, tm_, td;
    ymd_of(now, &ty, &tm_, &td);
    int today = (ty == s.month.year && tm_ == s.month.month) ? td : 0;
    bool past_month = s.month.year * 12 + s.month.month < ty * 12 + tm_;
    for (int d = 1; d <= s.month.days; d++) {
        int idx = s.month.first_weekday + d - 1, col = idx % 7, row = idx / 7;
        int x1 = a.x1 + col * w / 7, x2 = a.x1 + (col + 1) * w / 7 - 1, cx = (x1 + x2) / 2;
        int y0 = top + row * ch;
        bool past = past_month || (today && d < today);
        if (d == today) rect(layer, cx - UI_S(20), y0 + UI_S(3), cx + UI_S(20), y0 + UI_S(27), UI_COLOR_ACCENT, UI_S(6));
        char num[4];
        snprintf(num, sizeof(num), "%d", d);
        text(layer, x1, y0 + UI_S(4), x2, num, ui_font_text,
             d == today ? lv_color_black() : past ? UI_COLOR_MUTED : UI_COLOR_TEXT, LV_TEXT_ALIGN_CENTER);
        int n = s.month.counts[d - 1] > 3 ? 3 : s.month.counts[d - 1];
        for (int i = 0; i < n; i++) {
            int dx = cx - (n - 1) * UI_S(6) + i * UI_S(12), dy = y0 + ch - UI_S(7);
            rect(layer, dx - UI_S(3), dy - UI_S(3), dx + UI_S(3), dy + UI_S(3), past ? UI_COLOR_MUTED : kTime, LV_RADIUS_CIRCLE);
        }
    }
}

// ---- views ----

static void set_footer(const char *extra = nullptr)
{
    if (!s_footer) return;
    char buf[112];
    lv_color_t color = UI_COLOR_MUTED;
    if (s.msg[0] && (int32_t)(s.msg_until - lv_tick_get()) > 0) {
        snprintf(buf, sizeof(buf), "%s%s", s.msg_error ? LV_SYMBOL_WARNING "  " : LV_SYMBOL_BLUETOOTH "  ", s.msg);
        if (s.msg_error) color = lv_palette_main(LV_PALETTE_RED);
    } else if (ble_link_state() == BleState::Receiving) {
        snprintf(buf, sizeof(buf), LV_SYMBOL_BLUETOOTH "  Receiving...");
    } else if (extra) {
        snprintf(buf, sizeof(buf), "%s", extra);
    } else if (s.agenda->valid) {
        // Say when it was sent, and warn when that was a while ago.
        time_t got = s.agenda->received, now = time(nullptr);
        long days = got && now > got ? (long)((now - got) / 86400) : 0;
        if (days >= 2) {
            snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING "  Last sent %ld days ago (%s)", days, s.agenda->updated);
            color = lv_palette_main(LV_PALETTE_ORANGE);
        } else {
            snprintf(buf, sizeof(buf), "Sent %s", s.agenda->updated);
        }
        if (ble_link_state() == BleState::Connected) strncat(buf, "    " LV_SYMBOL_BLUETOOTH " connected", sizeof(buf) - strlen(buf) - 1);
    } else {
        buf[0] = 0;
    }
    lv_obj_set_style_text_color(s_footer, color, 0);
    lv_label_set_text(s_footer, buf);
}

// List view title: the date and the time now.
static void set_list_title()
{
    if (!s_title || s.view != View::List) return;
    char title[48], t[16];
    time_t now = time(nullptr);
    if (!rtc_time_valid()) {
        lv_label_set_text(s_title, "Calendar");
        return;
    }
    struct tm tm;
    localtime_r(&now, &tm);
    ui_format_time(t, sizeof(t), tm.tm_hour, tm.tm_min);
    snprintf(title, sizeof(title), "%s %s %d   %s", kShortDays[tm.tm_wday], kShortMonths[tm.tm_mon], tm.tm_mday, t);
    lv_label_set_text(s_title, title);
}

// Fill the drawn object for the current view from the data in `s`.
static void refill()
{
    s.minute_key = (int)(time(nullptr) / 60);
    if (s.view == View::Month) {
        char title[32];
        snprintf(title, sizeof(title), "%s %d", kMonthNames[s.month_m - 1], s.month_y);
        lv_label_set_text(s_title, title);
        if (!s.month.valid) set_footer("This month was not sent");
        else set_footer("Tap a day to see it");
        lv_obj_invalidate(s_drawn);
        return;
    }
    const CalAgenda *a = s.view == View::List ? s.agenda : s.day;
    set_list_title();
    if (s.view == View::Day) {
        time_t t = midnight(s.day_y, s.day_m, s.day_d);
        struct tm tm;
        localtime_r(&t, &tm);
        char title[32];
        snprintf(title, sizeof(title), "%s %s %d", kShortDays[tm.tm_wday], kShortMonths[tm.tm_mon], tm.tm_mday);
        lv_label_set_text(s_title, title);
    }
    build_rows(a, s.view == View::List);
    if (s.view == View::Day && !s.day->valid) set_footer("This day was not sent");
    else set_footer();
    // Restart the scrolling only when the text changed (not on the minute refresh).
    uint32_t sig = 2166136261u;
    for (int i = 0; i < s.row_count; i++) {
        const char *lines[] = {s.rows[i].line1, s.rows[i].line2};
        for (const char *p : lines) {
            for (; *p; p++) sig = (sig ^ (uint8_t)*p) * 16777619u;
            sig = (sig ^ 0xFF) * 16777619u;
        }
    }
    if (sig != s.text_sig) {
        s.text_sig = sig;
        s.marquee_start = lv_tick_get();
    }
    for (int i = 0; i < s.row_count; i++) {
        s.rows[i].off1 = s.rows[i].w1 ? marquee_offset(s.rows[i].w1) : 0;
        s.rows[i].off2 = s.rows[i].w2 ? marquee_offset(s.rows[i].w2) : 0;
    }
    int h = 0;
    for (int i = 0; i < s.row_count; i++) h += s.rows[i].h;
    lv_obj_set_height(s_drawn, h > 0 ? h : UI_S(1));
    lv_obj_invalidate(s_drawn);
}

// Days and months come straight from what was sent (kept in memory).
static void load_day()
{
    s.waiting = false;
    if (!calendar_get_day(s.day_y, s.day_m, s.day_d, s.day)) {
        // Not sent: show the day with no rows rather than nothing at all.
        s.day->valid = false;
        s.day->day_count = 0;
    }
}

static void load_month()
{
    s.waiting = false;
    if (s.agenda->month.valid && s.agenda->month.year == s.month_y && s.agenda->month.month == s.month_m) {
        s.month = s.agenda->month;
        return;
    }
    calendar_get_month(s.month_y, s.month_m, &s.month);
}

static void step(int dir)
{
    if (s.view == View::Month) {
        int idx = s.month_y * 12 + s.month_m - 1 + dir;
        s.month_y = idx / 12;
        s.month_m = idx % 12 + 1;
        load_month();
    } else if (s.view == View::Day) {
        ymd_of(midnight(s.day_y, s.day_m, s.day_d, dir) + 12 * 3600, &s.day_y, &s.day_m, &s.day_d);
        load_day();
    } else {
        return;
    }
    refill();
}

static void on_back(lv_event_t *)
{
    if (s.view == View::Day) {  // back to the month the day was picked from
        s.view = View::Month;
        load_month();
    } else if (s.view == View::Month) {
        s.view = View::List;
    } else {
        screen_settings_show();
        return;
    }
    show();
}
static void on_prev(lv_event_t *) { step(-1); }
static void on_next(lv_event_t *) { step(1); }

static void on_toggle(lv_event_t *)
{
    if (s.view == View::List) {
        int d;
        ymd_of(time(nullptr), &s.month_y, &s.month_m, &d);
        s.view = View::Month;
        load_month();
    } else {
        s.view = View::List;
        s.waiting = false;
    }
    show();
}

static void on_month_click(lv_event_t *e)
{
    if (!s.month.valid) return;
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target_obj(e), &a);
    int w = a.x2 - a.x1 + 1, top = a.y1 + WEEKDAY_H, ch = (a.y2 - top + 1) / month_rows();
    if (p.y < top || ch <= 0 || w <= 0) return;
    int col = (p.x - a.x1) * 7 / w, row = (p.y - top) / ch;
    int d = row * 7 + col - s.month.first_weekday + 1;
    if (col < 0 || col > 6 || d < 1 || d > s.month.days) return;
    s.day_y = s.month.year;
    s.day_m = s.month.month;
    s.day_d = d;
    s.view = View::Day;
    load_day();
    show();
}

static void on_gesture(lv_event_t *)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    if (dir == LV_DIR_LEFT) step(1);
    else if (dir == LV_DIR_RIGHT) step(-1);
}

// Back to today's list after a while without a touch (someone left it on a
// month or a day).
#define IDLE_BACK_TO_LIST_MS (2 * 60 * 1000)

static void update(lv_timer_t *)
{
    uint32_t gen = calendar_generation();
    bool changed = false;
    if (gen != s.generation) {
        bool had = s.agenda->valid;
        s.generation = gen;
        if (!calendar_get(s.agenda)) s.agenda->valid = false;
        if (had != s.agenda->valid) {  // first calendar (or none): rebuild the screen
            show();
            return;
        }
        changed = true;
        if (s.view == View::Month) load_month();
        if (s.view == View::Day) load_day();
    }
    unsigned seq = ble_link_message(s.msg, sizeof(s.msg), &s.msg_error);
    if (seq != s.msg_seq) {
        s.msg_seq = seq;
        s.msg_until = lv_tick_get() + 15000;
    }
    if (s.view != View::List && lv_display_get_inactive_time(nullptr) > IDLE_BACK_TO_LIST_MS) {
        s.view = View::List;
        show();
        return;
    }
    if (!s.agenda->valid) {
        if (s_footer) set_footer();
        return;
    }
    if (changed || (int)(time(nullptr) / 60) != s.minute_key) refill();
    else if (s.view == View::Month) {
        if (!s.month.valid) set_footer("This month was not sent");
        else set_footer("Tap a day to see it");
    } else if (s.view == View::Day && !s.day->valid) set_footer("This day was not sent");
    else set_footer();
}

// Before the first calendar arrives: how to send one.
static void show_welcome(lv_obj_t *scr, lv_obj_t *content)
{
    lv_obj_set_flex_align(content, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *l = lv_label_create(content);
    lv_obj_set_width(l, lv_pct(100));
    lv_obj_set_style_text_color(l, UI_COLOR_TEXT, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(l, LV_SYMBOL_BLUETOOTH "  Waiting for a calendar over Bluetooth\n\n"
                         "On your phone, open dgtown.github.io/unraid-calendar\n"
                         "(or run send_to_display.py on a computer)\n"
                         "and send to \"" BLE_NAME "\".");
    s_footer = lv_label_create(content);
    lv_obj_set_width(s_footer, lv_pct(100));
    lv_obj_set_style_text_font(s_footer, ui_font_small, 0);
    lv_obj_set_style_text_align(s_footer, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_footer, "");
    ui_screen_timer(scr, update, 1000);
    ui_load(scr);
}

static void show()
{
    if (!s.agenda || !s.day || !s.rows) return;

    lv_obj_t *scr;
    s_content = ui_page_create("Calendar", s.view == View::List ? LV_SYMBOL_SETTINGS : LV_SYMBOL_LEFT, on_back, &scr);
    s_title = lv_obj_get_child(scr, 1);
    s_prev = s_next = s_footer = s_drawn = nullptr;

    if (!s.agenda->valid) {
        show_welcome(scr, s_content);
        return;
    }

    lv_obj_t *toggle = ui_bar_button(scr, "", LV_ALIGN_TOP_RIGHT, -UI_S(6), on_toggle);
    s_toggle_label = lv_obj_get_child(toggle, 0);
    lv_obj_set_style_text_font(s_toggle_label, ui_font_small, 0);
    lv_label_set_text(s_toggle_label, s.view == View::List ? "Month" : "List");

    if (s.view != View::List) {
        lv_obj_set_style_text_font(s_title, ui_font_text, 0);
        lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, UI_S(16));
        // Previous / next flank the title, drawn plainly so they do not look like Back.
        s_prev = ui_bar_button(scr, LV_SYMBOL_LEFT, LV_ALIGN_TOP_LEFT, UI_S(76), on_prev);
        s_next = ui_bar_button(scr, LV_SYMBOL_RIGHT, LV_ALIGN_TOP_RIGHT, -UI_S(76), on_next);
        lv_obj_t *arrows[] = {s_prev, s_next};
        for (lv_obj_t *b : arrows) {
            lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
            lv_obj_set_style_shadow_width(b, 0, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(b, 0), UI_COLOR_ACCENT, 0);
        }
        lv_obj_add_event_cb(scr, on_gesture, LV_EVENT_GESTURE, nullptr);
    }

    s_drawn = lv_obj_create(s_content);
    lv_obj_remove_style_all(s_drawn);
    if (s.view == View::Month) {
        lv_obj_remove_flag(s_content, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_pad_row(s_content, UI_S(2), 0);
        lv_obj_set_width(s_drawn, lv_pct(100));
        lv_obj_set_flex_grow(s_drawn, 1);
        lv_obj_add_event_cb(s_drawn, draw_month, LV_EVENT_DRAW_MAIN, nullptr);
        lv_obj_add_event_cb(s_drawn, on_month_click, LV_EVENT_CLICKED, nullptr);
    } else {
        lv_obj_set_size(s_drawn, lv_pct(100), UI_S(1));
        lv_obj_remove_flag(s_drawn, LV_OBJ_FLAG_CLICKABLE);  // drags scroll the list
        lv_obj_add_event_cb(s_drawn, draw_list, LV_EVENT_DRAW_MAIN, nullptr);
    }

    s_footer = lv_label_create(s_content);
    lv_obj_set_width(s_footer, lv_pct(100));
    lv_obj_set_style_text_font(s_footer, ui_font_small, 0);
    lv_obj_set_style_text_color(s_footer, UI_COLOR_MUTED, 0);
    lv_obj_set_style_text_align(s_footer, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_footer, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_footer, "");

    lv_obj_update_layout(scr);  // the rows need the content width
    refill();
    ui_screen_timer(scr, update, 1000);
    if (s.view != View::Month) ui_screen_timer(scr, marquee_tick, MARQUEE_TICK_MS);
    ui_load(scr);
}

void screen_calendar_show()
{
    if (!s.agenda) s.agenda = calendar_alloc();
    if (!s.day) s.day = calendar_alloc();
    if (!s.rows) s.rows = (Row *)heap_caps_calloc(MAX_ROWS, sizeof(Row), MALLOC_CAP_SPIRAM);
    s.view = View::List;
    s.waiting = false;
    s.text_sig = 0;
    s.generation = calendar_generation();
    if (s.agenda && !calendar_get(s.agenda)) s.agenda->valid = false;
    show();
}
