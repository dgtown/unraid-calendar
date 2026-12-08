package io.github.dgtown.calendarsender

import android.content.Context
import android.content.SharedPreferences
import io.github.dgtown.calendarsender.ble.Display
import io.github.dgtown.calendarsender.core.DAY
import io.github.dgtown.calendarsender.core.Packed
import io.github.dgtown.calendarsender.core.buildMessages
import io.github.dgtown.calendarsender.core.looksLikeCalendar
import io.github.dgtown.calendarsender.core.parseIcs
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.text.DateFormat
import java.time.LocalDate
import java.time.format.DateTimeFormatter
import java.util.Date
import java.util.Locale
import java.util.UUID

/** The app's settings and what happened last. */
class Settings(context: Context) {
    private val p: SharedPreferences = context.getSharedPreferences("settings", Context.MODE_PRIVATE)

    var url: String
        get() = p.getString("url", "") ?: ""
        set(v) = p.edit().putString("url", v.trim()).apply()
    /** The calendar links: one per line (commas and spaces work too). */
    val urls: List<String>
        get() = url.split(Regex("[\\s,]+")).map { it.trim() }.filter { it.isNotEmpty() }.distinct()
    var weeks: Int
        get() = p.getInt("weeks", 6)
        set(v) = p.edit().putInt("weeks", v).apply()
    var auto: Boolean
        get() = p.getBoolean("auto", false)
        set(v) = p.edit().putBoolean("auto", v).apply()
    /** How often to send again while near the display. */
    var everyMinutes: Int
        get() = p.getInt("every", 60)
        set(v) = p.edit().putInt("every", v).apply()

    /** Identifies this phone to the display (it only takes calendars from the phone it knows). */
    val key: String
        get() = p.getString("key", null) ?: UUID.randomUUID().toString().replace("-", "").also {
            p.edit().putString("key", it).apply()
        }

    var lastAttempt: Long
        get() = p.getLong("lastAttempt", 0)
        set(v) = p.edit().putLong("lastAttempt", v).apply()
    var lastSuccess: Long
        get() = p.getLong("lastSuccess", 0)
        set(v) = p.edit().putLong("lastSuccess", v).apply()
    var lastResult: String
        get() = p.getString("lastResult", "") ?: ""
        set(v) = p.edit().putString("lastResult", v).apply()

    fun listen(l: SharedPreferences.OnSharedPreferenceChangeListener) = p.registerOnSharedPreferenceChangeListener(l)
    fun unlisten(l: SharedPreferences.OnSharedPreferenceChangeListener) = p.unregisterOnSharedPreferenceChangeListener(l)
}

class SendResult(val ok: Boolean, val message: String, val packed: Packed? = null, val nothingNearby: Boolean = false)

object Sender {
    private val lock = Mutex()

    /** The last good copy of each link, so a link that's down doesn't empty the display. */
    private fun cacheFile(context: Context, url: String): File {
        val hash = java.security.MessageDigest.getInstance("SHA-1").digest(url.toByteArray())
            .joinToString("") { "%02x".format(it) }.take(16)
        return File(context.filesDir, "cal-$hash.ics")
    }

    fun time(ms: Long): String = DateFormat.getTimeInstance(DateFormat.SHORT).format(Date(ms))

    private fun fetch(url: String): String {
        val fixed = url.trim().replace(Regex("^webcals?://", RegexOption.IGNORE_CASE), "https://")
        val conn = URL(fixed).openConnection() as HttpURLConnection
        conn.connectTimeout = 30_000
        conn.readTimeout = 60_000
        conn.setRequestProperty("User-Agent", "calendar-display-sender")
        try {
            if (conn.responseCode !in 200..299) throw Exception("it answered ${conn.responseCode}")
            val text = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
            if (!looksLikeCalendar(text)) throw Exception("it didn't return a calendar")
            return text
        } finally {
            conn.disconnect()
        }
    }

    /** A short name for a link in messages: its host, plus its number when there are several. */
    private fun label(url: String, n: Int, of: Int): String {
        val host = try { URL(url.replace(Regex("^webcals?://", RegexOption.IGNORE_CASE), "https://")).host } catch (_: Exception) { "" }
        return if (of > 1) "link ${n + 1}${if (host.isNotEmpty()) " ($host)" else ""}" else "the link"
    }

    /**
     * The newest copy of every calendar link: fetched now, else the last good copy.
     * Second value: notes for the user about links that couldn't be read.
     */
    private fun calendars(context: Context, s: Settings): Pair<List<String>, String> {
        val urls = s.urls
        if (urls.isEmpty()) throw Exception("Paste your calendar's ICS link first.")
        val texts = ArrayList<String>()
        val notes = ArrayList<String>()
        urls.forEachIndexed { n, url ->
            val cache = cacheFile(context, url)
            try {
                val text = fetch(url)
                cache.writeText(text)
                texts.add(text)
            } catch (e: Exception) {
                val name = label(url, n, urls.size)
                if (cache.exists()) {
                    texts.add(cache.readText())
                    notes.add("Couldn't read $name (${e.message}), so used the copy from ${time(cache.lastModified())}.")
                } else {
                    notes.add("Couldn't read $name: ${e.message}.")
                }
            }
        }
        if (texts.isEmpty()) throw Exception(notes.joinToString(" "))
        return texts to notes.joinToString(" ").let { if (it.isEmpty()) "" else " $it" }
    }

    /** Builds what would be sent, without Bluetooth (for the preview). */
    suspend fun pack(context: Context): Pair<Packed, String> = withContext(Dispatchers.IO) {
        val s = Settings(context)
        val (texts, note) = calendars(context, s)
        val now = System.currentTimeMillis() / 1000
        // All the calendars together, as one.
        val events = texts.flatMap { parseIcs(it, now - 8 * DAY, now + (s.weeks * 7 + 2) * DAY) }.sortedBy { it.start }
        buildMessages(events, s.key, now = now, weeksAhead = s.weeks) to note
    }

    /**
     * Reads the calendar and sends it to every display in range.
     * [quiet]: a background run, where not finding a display is normal and not an error.
     */
    suspend fun send(context: Context, quiet: Boolean = false, say: (String) -> Unit = {}): SendResult = lock.withLock {
        val s = Settings(context)
        s.lastAttempt = System.currentTimeMillis()
        val result = try {
            say("Looking for $DISPLAY...")
            val devices = Display.scan(context)
            if (devices.isEmpty()) {
                SendResult(false, "Didn't find $DISPLAY. Is it on, nearby, and away from its home Wi-Fi?", nothingNearby = true)
            } else {
                say("Reading your calendar...")
                val (out, note) = pack(context)
                val through = LocalDate.parse(out.to).format(DateTimeFormatter.ofPattern("MMM d", Locale.getDefault()))
                val fits = if (out.days - 7 >= s.weeks * 7) "" else " (that's all that fits)"
                val sent = ArrayList<String>()
                val failed = ArrayList<String>()
                devices.forEachIndexed { n, d ->
                    val which = if (devices.size > 1) " ${n + 1} of ${devices.size}" else ""
                    try {
                        say("Sending to display$which...")
                        Display.send(context, d, out.lines) { i, total ->
                            if (i % 10 == 0 || i == total) say("Sending to display$which... $i/$total")
                        }
                        sent.add(d.address)
                    } catch (e: Exception) {
                        failed.add(if (devices.size > 1) "Display$which: ${e.message}" else (e.message ?: "failed"))
                    }
                }
                val now = System.currentTimeMillis()
                val head = when {
                    sent.isEmpty() -> "Not sent. "
                    devices.size > 1 -> "Sent ${out.events} events, through $through$fits, to ${sent.size} of ${devices.size} displays at ${time(now)}. "
                    else -> "Sent ${out.events} events, through $through$fits, at ${time(now)}. "
                }
                if (sent.isNotEmpty()) s.lastSuccess = now
                SendResult(sent.isNotEmpty(), (head + failed.joinToString(" ") + note).trim(), out)
            }
        } catch (e: Exception) {
            SendResult(false, "Not sent: ${e.message}")
        }
        // A background run that simply wasn't near the display keeps the last real result on screen.
        if (!(quiet && result.nothingNearby)) s.lastResult = result.message
        result
    }

    const val DISPLAY = Display.NAME
}
