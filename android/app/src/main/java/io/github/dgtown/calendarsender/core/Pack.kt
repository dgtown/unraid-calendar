package io.github.dgtown.calendarsender.core

import biweekly.Biweekly
import biweekly.component.VEvent
import biweekly.util.ICalDate
import java.text.Normalizer
import java.time.Instant
import java.time.LocalDate
import java.time.ZoneId
import java.time.ZonedDateTime
import java.util.Date
import java.util.TimeZone

/*
 * Calendar (.ics) -> the messages the Bluetooth display understands.
 *
 * This is a line-for-line port of desktop/send_to_display.py (itself the same as phone/pack.js),
 * so the display gets exactly what the phone page and the Python app send. Everything is in the
 * phone's own time zone (the JVM default).
 *
 * Messages, one JSON per line (see display/src/main.cpp, "Bluetooth"):
 *   hello  {type, v, key, now, offset, updated, from, to}
 *   day    {type, date, off, title, long, events: [{title, where, allDay, time, end, start, stop, repeats}]}
 *   month  {type, ym, title, year, month, firstWeekday, days, counts}
 *   end    {type}
 */

const val DAY = 86_400L
const val MAX_PER_DAY = 30
const val MAX_BYTES = 46 * 1024 // the display keeps up to 48 KB

private val WEEKDAYS = listOf("Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat")
private val WEEKDAYS_LONG = listOf("Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday")
private val MONTHS = listOf("Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec")
private val MONTHS_LONG = listOf(
    "January", "February", "March", "April", "May", "June", "July", "August",
    "September", "October", "November", "December",
)

/** One occurrence of an event. Times are epoch seconds. */
data class Occurrence(
    val title: String,
    val location: String,
    val allDay: Boolean,
    val start: Long,
    val end: Long,
    val recurring: Boolean,
)

data class Packed(
    val lines: List<String>,
    val from: String,
    val to: String,
    val days: Int,
    val events: Int,
    val bytes: Int,
)

// ---------------------------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------------------------

private val SWAPS = listOf(
    Regex("[‘’‚′]") to "'",
    Regex("[“”„″]") to "\"",
    Regex("[–—−]") to "-",
    Regex("…") to "...",
    Regex("[  -​  ]") to " ",
)
private val COMBINING = Regex("\\p{M}")
private val NOT_ASCII = Regex("[^\\x20-\\x7E]")
private val SPACES = Regex("\\s+")

/** The display's fonts only have ASCII: swap common punctuation, drop accents and the rest. */
fun asciiText(s: String?, limit: Int = 120): String {
    if (s.isNullOrEmpty()) return ""
    var out: String = s
    for ((pattern, repl) in SWAPS) out = pattern.replace(out, repl)
    out = Normalizer.normalize(out, Normalizer.Form.NFKD)
    out = COMBINING.replace(out, "")
    out = NOT_ASCII.replace(out, "")
    out = SPACES.replace(out, " ").trim()
    return if (out.length > limit) out.substring(0, limit - 3).trimEnd() + "..." else out
}

private fun zone(): ZoneId = ZoneId.systemDefault()
private fun local(ts: Long): ZonedDateTime = Instant.ofEpochSecond(ts).atZone(zone())
private fun midnight(d: LocalDate): Long = d.atStartOfDay(zone()).toEpochSecond()
private fun weekday(d: LocalDate) = d.dayOfWeek.value % 7 // Sunday = 0

/** 9:30 AM, like the phone page. */
fun clock(dt: ZonedDateTime): String {
    val h = if (dt.hour % 12 == 0) 12 else dt.hour % 12
    return "$h:${"%02d".format(dt.minute)} ${if (dt.hour < 12) "AM" else "PM"}"
}

// ---------------------------------------------------------------------------------------------
// Reading the .ics
// ---------------------------------------------------------------------------------------------

private val CALENDAR = Regex("BEGIN:VCALENDAR", RegexOption.IGNORE_CASE)
private val CANCELLED_TITLE = Regex("^\\s*(canceled|cancelled)\\s*:", RegexOption.IGNORE_CASE)

fun looksLikeCalendar(text: String) = CALENDAR.containsMatchIn(text)

private fun cancelled(ev: VEvent): Boolean {
    if (ev.status?.value?.equals("CANCELLED", ignoreCase = true) == true) return true
    // Outlook marks cancelled meetings in the title rather than STATUS.
    return CANCELLED_TITLE.containsMatchIn(ev.summary?.value ?: "")
}

/** A date-only value (all day) -> that calendar date, whatever zone the parser used. */
private fun dateOf(d: ICalDate): LocalDate {
    val raw = d.rawComponents
    return if (raw != null) LocalDate.of(raw.year, raw.month, raw.date)
    else Instant.ofEpochMilli(d.time).atZone(zone()).toLocalDate()
}

/**
 * .ics text -> occurrences overlapping [start, end) (epoch seconds), sorted by start.
 */
fun parseIcs(text: String, start: Long, end: Long): List<Occurrence> {
    require(looksLikeCalendar(text)) { "That isn't a calendar (.ics) file" }
    val ical = Biweekly.parse(text).first() ?: throw IllegalArgumentException("Couldn't read the calendar")
    val tzInfo = ical.timezoneInfo
    val events = ical.events

    // Events that repeat (or are a changed copy of one that does).
    val repeating = events.filter {
        it.recurrenceRule != null || it.recurrenceDates.isNotEmpty() || it.recurrenceId != null
    }.mapNotNull { it.uid?.value }.toSet()
    // Occurrences replaced by a changed copy (RECURRENCE-ID): skip them in the series.
    val replaced = HashMap<String, MutableSet<Long>>()
    for (ev in events) {
        val rid = ev.recurrenceId?.value ?: continue
        val uid = ev.uid?.value ?: continue
        replaced.getOrPut(uid) { HashSet() }.add(rid.time)
    }

    val rows = ArrayList<Occurrence>()
    fun add(ev: VEvent, s: Long, e0: Long, allDay: Boolean) {
        var e = e0
        if (e <= s) e = s + (if (allDay) DAY else 0)
        if (!(s < end && (e > start || (e == s && s >= start)))) return
        rows.add(
            Occurrence(
                title = ev.summary?.value ?: "",
                location = ev.location?.value ?: "",
                allDay = allDay,
                start = s,
                end = e,
                recurring = ev.uid?.value in repeating,
            )
        )
    }

    for (ev in events) {
        try {
            val ds = ev.dateStart?.value ?: continue
            if (cancelled(ev)) continue
            val allDay = !ds.hasTime()
            val de = ev.dateEnd?.value
            val dur = ev.duration?.value

            if (allDay) {
                val day0 = dateOf(ds)
                val days: Long = when {
                    de != null -> java.time.temporal.ChronoUnit.DAYS.between(day0, dateOf(de))
                    dur != null -> dur.toMillis() / (DAY * 1000)
                    else -> 0
                }
                val series = ev.recurrenceRule != null || ev.recurrenceDates.isNotEmpty()
                if (!series || ev.recurrenceId != null) {
                    add(ev, midnight(day0), midnight(day0.plusDays(days)), true)
                    continue
                }
                val skip = replaced[ev.uid?.value].orEmpty()
                val it = ev.getDateIterator(TimeZone.getDefault())
                var n = 0
                while (it.hasNext() && n++ < 100_000) {
                    val d: Date = it.next()
                    val day = Instant.ofEpochMilli(d.time).atZone(zone()).toLocalDate()
                    val s = midnight(day)
                    if (s >= end) break
                    if (d.time in skip) continue
                    add(ev, s, midnight(day.plusDays(days)), true)
                }
                continue
            }

            val s0 = ds.time / 1000
            val lenS: Long = when {
                de != null -> de.time / 1000 - s0
                dur != null -> dur.toMillis() / 1000
                else -> 0
            }
            val series = ev.recurrenceRule != null || ev.recurrenceDates.isNotEmpty()
            if (!series || ev.recurrenceId != null) {
                add(ev, s0, s0 + lenS, false)
                continue
            }
            // Repeat in the event's own zone so it stays at the same wall-clock time across DST.
            val tz = tzInfo.getTimezone(ev.dateStart)?.timeZone
                ?: if (ds.rawComponents?.isUtc == true) TimeZone.getTimeZone("UTC") else TimeZone.getDefault()
            val skip = replaced[ev.uid?.value].orEmpty()
            val it = ev.getDateIterator(tz)
            val from = start - lenS - 2 * DAY
            if (from > s0) it.advanceTo(Date(from * 1000))
            var n = 0
            while (it.hasNext() && n++ < 100_000) {
                val d: Date = it.next()
                val s = d.time / 1000
                if (s >= end) break
                if (d.time in skip) continue
                add(ev, s, s + lenS, false)
            }
        } catch (err: Exception) {
            // One odd event shouldn't stop the rest.
            System.err.println("skipped an event: ${err.message}")
        }
    }
    rows.sortBy { it.start }
    return rows
}

// ---------------------------------------------------------------------------------------------
// Messages
// ---------------------------------------------------------------------------------------------

private fun overlaps(e: Occurrence, a: Long, b: Long) =
    e.start < b && (e.end > a || (e.end == e.start && e.start >= a))

/** One day, like the server's /api/display. */
fun buildDay(events: List<Occurrence>, day: LocalDate): Map<String, Any?> {
    val a = midnight(day)
    val b = midnight(day.plusDays(1))
    val todays = events.filter { overlaps(it, a, b) }
        .sortedWith(compareBy<Occurrence>({ !it.allDay }, { it.start }))
    val items = todays.take(MAX_PER_DAY).map { e ->
        val startsToday = e.start >= a
        val endsToday = e.end <= b
        linkedMapOf<String, Any?>(
            "title" to asciiText(e.title, 80).ifEmpty { "(no title)" },
            "where" to asciiText(e.location, 60),
            "allDay" to e.allDay,
            "time" to if (e.allDay) "All day" else if (startsToday) clock(local(e.start)) else "cont.",
            "end" to if (e.allDay) "" else if (endsToday) clock(local(e.end)) else "",
            "start" to e.start,
            "stop" to e.end,
            "repeats" to e.recurring,
        )
    }
    val noon = day.atTime(12, 0).atZone(zone())
    val wd = weekday(day)
    return linkedMapOf(
        "type" to "day",
        "date" to day.toString(),
        "off" to noon.offset.totalSeconds,
        "title" to "${WEEKDAYS[wd]} ${MONTHS[day.monthValue - 1]} ${day.dayOfMonth}",
        "long" to "${WEEKDAYS_LONG[wd]}, ${MONTHS_LONG[day.monthValue - 1]} ${day.dayOfMonth}",
        "events" to items,
    )
}

fun buildMonth(events: List<Occurrence>, year: Int, month: Int): Map<String, Any?> {
    val first = LocalDate.of(year, month, 1)
    val n = first.lengthOfMonth()
    val counts = (0 until n).map { d ->
        val day = first.plusDays(d.toLong())
        val a = midnight(day)
        val b = midnight(day.plusDays(1))
        events.count { overlaps(it, a, b) }
    }
    return linkedMapOf(
        "type" to "month", "ym" to "%d-%02d".format(year, month),
        "title" to "${MONTHS_LONG[month - 1]} $year",
        "year" to year, "month" to month, "firstWeekday" to weekday(first), "days" to n, "counts" to counts,
    )
}

/** Everything to send, as lines of JSON. Trims days off the end until it fits the display. */
fun buildMessages(
    events: List<Occurrence>,
    key: String,
    now: Long = System.currentTimeMillis() / 1000,
    daysBack: Int = 7,
    weeksAhead: Int = 6,
    maxBytes: Int = MAX_BYTES,
): Packed {
    val nowDt = local(now)
    val first = nowDt.toLocalDate().minusDays(daysBack.toLong())
    var nDays = daysBack + weeksAhead * 7
    val dayMsgs = (0 until nDays).map { buildDay(events, first.plusDays(it.toLong())) }

    fun build(n: Int): Pair<List<String>, Map<String, Any?>> {
        val last = first.plusDays((n - 1).toLong())
        val months = ArrayList<Map<String, Any?>>()
        var y = first.year
        var m = first.monthValue
        while (y < last.year || (y == last.year && m <= last.monthValue)) {
            months.add(buildMonth(events, y, m))
            if (++m > 12) { m = 1; y++ }
        }
        val hello = linkedMapOf<String, Any?>(
            "type" to "hello", "v" to 1, "key" to key, "now" to now,
            "offset" to nowDt.offset.totalSeconds,
            "updated" to asciiText("${WEEKDAYS[weekday(nowDt.toLocalDate())]} ${clock(nowDt)}"),
            "from" to first.toString(), "to" to last.toString(),
        )
        val all = listOf(hello) + dayMsgs.take(n) + months + listOf(mapOf("type" to "end"))
        return all.map { Json.write(it) } to hello
    }

    fun size(lines: List<String>) = lines.subList(1, lines.size - 1).sumOf { it.length + 1 } // what the display stores

    var (lines, hello) = build(nDays)
    while (size(lines) > maxBytes && nDays > daysBack + 1) {
        nDays--
        val r = build(nDays)
        lines = r.first
        hello = r.second
    }
    return Packed(
        lines = lines,
        from = hello["from"] as String,
        to = hello["to"] as String,
        days = nDays,
        events = dayMsgs.take(nDays).sumOf { (it["events"] as List<*>).size },
        bytes = size(lines),
    )
}

/** Compact JSON, the same as JavaScript's JSON.stringify and Python's json.dumps(separators=(",", ":")). */
object Json {
    fun write(v: Any?): String = StringBuilder().also { put(it, v) }.toString()

    private fun put(sb: StringBuilder, v: Any?) {
        when (v) {
            null -> sb.append("null")
            is String -> str(sb, v)
            is Boolean, is Int, is Long -> sb.append(v.toString())
            is Map<*, *> -> {
                sb.append('{')
                var first = true
                for ((k, value) in v) {
                    if (!first) sb.append(',')
                    first = false
                    str(sb, k.toString())
                    sb.append(':')
                    put(sb, value)
                }
                sb.append('}')
            }
            is Iterable<*> -> {
                sb.append('[')
                var first = true
                for (x in v) {
                    if (!first) sb.append(',')
                    first = false
                    put(sb, x)
                }
                sb.append(']')
            }
            else -> throw IllegalArgumentException("can't write ${v::class}")
        }
    }

    private fun str(sb: StringBuilder, s: String) {
        sb.append('"')
        for (c in s) {
            when {
                c == '"' -> sb.append("\\\"")
                c == '\\' -> sb.append("\\\\")
                c == '\n' -> sb.append("\\n")
                c == '\r' -> sb.append("\\r")
                c == '\t' -> sb.append("\\t")
                c < ' ' || c > '~' -> sb.append("\\u%04x".format(c.code))
                else -> sb.append(c)
            }
        }
        sb.append('"')
    }
}
