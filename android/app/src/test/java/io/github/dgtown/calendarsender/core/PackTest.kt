package io.github.dgtown.calendarsender.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.BeforeClass
import org.junit.Test
import java.io.File
import java.time.Instant
import java.time.LocalDateTime
import java.time.ZoneId
import java.util.TimeZone

/**
 * The same checks as desktop/test_send_to_display.py, on the same calendar. In CI the Python app's
 * output for this calendar is also compared line for line (EXPECTED_LINES).
 */
class PackTest {
    companion object {
        private const val KEY = "abcdefgh12345678"
        private val ZONE = ZoneId.of("America/New_York")
        private val NOW = LocalDateTime.of(2026, 11, 23, 8, 0).atZone(ZONE).toEpochSecond() // Mon Nov 23 2026, 8 AM

        @BeforeClass @JvmStatic
        fun zone() {
            TimeZone.setDefault(TimeZone.getTimeZone(ZONE))
        }

        fun ics(): String = PackTest::class.java.getResource("/outlook.ics")!!.readText()

        fun packed() = buildMessages(parseIcs(ics(), NOW - 8 * DAY, NOW + 44 * DAY), KEY, now = NOW, weeksAhead = 6)
    }

    private fun dayOfMonth(ts: Long) = Instant.ofEpochSecond(ts).atZone(ZONE).dayOfMonth
    private fun hour(ts: Long) = Instant.ofEpochSecond(ts).atZone(ZONE).hour

    @Test
    fun recurringOutlookEventsWithExceptionsAndCancelled() {
        val rows = parseIcs(ics(), NOW - 8 * DAY, NOW + 14 * DAY)
        val standups = rows.filter { "Stand" in it.title }
        val days = standups.map { dayOfMonth(it.start) }
        assertTrue(23 in days)
        assertFalse(24 in days)
        val moved = standups.single { dayOfMonth(it.start) == 25 }
        assertEquals("Stand-up (moved)", moved.title)
        assertEquals(11, hour(moved.start))
        assertFalse(rows.any { "Budget" in it.title })
        assertFalse(rows.single { it.title == "Thanksgiving" }.recurring)
    }

    @Test
    fun messagesMatchThePhonePage() {
        val out = packed()
        assertEquals(
            """{"type":"hello","v":1,"key":"$KEY","now":$NOW,"offset":-18000,"updated":"Mon 8:00 AM","from":"2026-11-16","to":"2027-01-03"}""",
            out.lines.first(),
        )
        assertEquals("""{"type":"end"}""", out.lines.last())
        val day = out.lines.single { "\"date\":\"2026-11-23\"" in it }
        assertEquals(
            """{"type":"day","date":"2026-11-23","off":-18000,"title":"Mon Nov 23","long":"Monday, November 23",""" +
                """"events":[{"title":"Stand-up \"daily\"","where":"Room 4 cafe","allDay":false,"time":"9:30 AM",""" +
                """"end":"9:45 AM","start":1795444200,"stop":1795445100,"repeats":true}]}""",
            day,
        )
        val thanks = out.lines.single { "\"date\":\"2026-11-26\"" in it }
        assertTrue(""""time":"All day"""" in thanks && """"allDay":true""" in thanks && """"repeats":false""" in thanks)
        val months = out.lines.filter { "\"type\":\"month\"" in it }
        assertEquals(3, months.size)
        assertTrue(months[0].startsWith("""{"type":"month","ym":"2026-11","title":"November 2026","year":2026,"month":11,"firstWeekday":0,"days":30,"""))
        assertTrue(months[1].contains("\"ym\":\"2026-12\"") && months[2].contains("\"ym\":\"2027-01\""))
    }

    /** Line for line the same as the Python app (and so the phone page), when CI provides its output. */
    @Test
    fun sameAsThePythonApp() {
        val path = System.getenv("EXPECTED_LINES")
        assumeTrue("EXPECTED_LINES not set", !path.isNullOrEmpty())
        val expected = File(path!!).readLines().filter { it.isNotEmpty() }
        assertEquals(expected.joinToString("\n"), packed().lines.joinToString("\n"))
    }

    @Test
    fun trimsToFit() {
        val rows = (0 until 1200).map {
            Occurrence("Event $it " + "x".repeat(70), "Somewhere far away", false, NOW + it * 3600L, NOW + it * 3600L + 1800, false)
        }
        val out = buildMessages(rows, KEY, now = NOW, weeksAhead = 8)
        assertTrue(out.bytes <= MAX_BYTES && out.days < 7 + 56)
    }

    @Test
    fun ascii() {
        assertEquals("Cafe - \"hi\"...", asciiText("Café — “hi”… 😀"))
        assertEquals("a".repeat(77) + "...", asciiText("a".repeat(100), 80))
    }
}
