package io.github.dgtown.calendarsender

import android.Manifest
import android.annotation.SuppressLint
import android.content.Intent
import android.content.SharedPreferences
import android.net.Uri
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings as AndroidSettings
import android.text.Editable
import android.text.TextWatcher
import android.view.View
import android.widget.AdapterView
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.EditText
import android.widget.Spinner
import android.widget.Switch
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.activity.result.contract.ActivityResultContracts
import androidx.lifecycle.lifecycleScope
import io.github.dgtown.calendarsender.core.Packed
import kotlinx.coroutines.launch
import org.json.JSONObject
import java.time.LocalDate

class MainActivity : ComponentActivity() {
    private lateinit var s: Settings
    private lateinit var status: TextView
    private lateinit var days: TextView
    private lateinit var send: Button
    private lateinit var preview: Button
    private lateinit var auto: Switch
    private lateinit var battery: Button
    private var busy = false

    private val weekChoices = listOf(2, 4, 6, 8)
    private val everyChoices = listOf(15, 30, 60, 120, 240)

    /** What to do once Bluetooth is allowed. */
    private var afterPermission: (() -> Unit)? = null
    private val askBluetooth = registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { granted ->
        if (granted.values.all { it }) {
            afterPermission?.invoke()
        } else {
            status.text = "The app needs the Nearby devices permission to reach the display."
            if (auto.isChecked) auto.isChecked = false
        }
        afterPermission = null
    }

    private val prefsChanged = SharedPreferences.OnSharedPreferenceChangeListener { _, key ->
        if (key == "lastResult" && !busy) status.text = s.lastResult
    }

    @SuppressLint("SetTextI18n")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.main)
        s = Settings(this)
        status = findViewById(R.id.status)
        days = findViewById(R.id.days)
        send = findViewById(R.id.send)
        preview = findViewById(R.id.preview)
        auto = findViewById(R.id.auto)
        battery = findViewById(R.id.battery)

        val url = findViewById<EditText>(R.id.url)
        url.setText(s.url)
        url.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(t: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun onTextChanged(t: CharSequence?, a: Int, b: Int, c: Int) {}
            override fun afterTextChanged(e: Editable?) { s.url = e?.toString() ?: "" }
        })

        spinner(R.id.weeks, weekChoices.map { "$it weeks" }, weekChoices.indexOf(s.weeks).coerceAtLeast(2)) {
            s.weeks = weekChoices[it]
        }
        spinner(R.id.every, everyChoices.map { if (it < 60) "$it minutes" else if (it == 60) "1 hour" else "${it / 60} hours" },
            everyChoices.indexOf(s.everyMinutes).coerceAtLeast(2)) {
            if (s.everyMinutes != everyChoices[it]) {
                s.everyMinutes = everyChoices[it]
                Background.apply(this)
            }
        }

        auto.isChecked = s.auto
        auto.setOnCheckedChangeListener { _, on ->
            if (on && !Background.hasBluetoothPermission(this)) {
                withBluetooth { s.auto = true; Background.apply(this) }
            } else {
                s.auto = on
                Background.apply(this)
            }
        }

        send.setOnClickListener { withBluetooth { sendNow() } }
        preview.setOnClickListener { showPreview() }
        battery.setOnClickListener {
            @SuppressLint("BatteryLife")
            val i = Intent(AndroidSettings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS, Uri.parse("package:$packageName"))
            try { startActivity(i) } catch (_: Exception) { startActivity(Intent(AndroidSettings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS)) }
        }

        status.text = s.lastResult.ifEmpty { if (s.url.isEmpty()) "Paste your calendar link, then tap Send now near the display." else "" }
        Background.apply(this) // in case it was stopped
    }

    override fun onResume() {
        super.onResume()
        s.listen(prefsChanged)
        val pm = getSystemService(PowerManager::class.java)
        battery.visibility = if (pm.isIgnoringBatteryOptimizations(packageName)) View.GONE else View.VISIBLE
    }

    override fun onPause() {
        super.onPause()
        s.unlisten(prefsChanged)
    }

    private fun spinner(id: Int, labels: List<String>, selected: Int, picked: (Int) -> Unit) {
        val sp = findViewById<Spinner>(id)
        sp.adapter = ArrayAdapter(this, android.R.layout.simple_spinner_dropdown_item, labels)
        sp.setSelection(selected)
        sp.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
            override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) = picked(pos)
            override fun onNothingSelected(p: AdapterView<*>?) {}
        }
    }

    private fun withBluetooth(then: () -> Unit) {
        if (Background.hasBluetoothPermission(this)) return then()
        afterPermission = then
        askBluetooth.launch(arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT))
    }

    private fun setBusy(on: Boolean) {
        busy = on
        send.isEnabled = !on
        preview.isEnabled = !on
    }

    private fun sendNow() {
        if (busy) return
        setBusy(true)
        lifecycleScope.launch {
            val r = Sender.send(this@MainActivity) { msg -> runOnUiThread { status.text = msg } }
            status.text = r.message
            r.packed?.let { showDays(it) }
            setBusy(false)
        }
    }

    private fun showPreview() {
        if (busy) return
        setBusy(true)
        status.text = "Reading your calendar..."
        lifecycleScope.launch {
            try {
                val (out, note) = Sender.pack(this@MainActivity)
                status.text = ("Would send ${out.events} events (${out.bytes / 1024} KB). Nothing was sent. $note").trim()
                showDays(out)
            } catch (e: Exception) {
                status.text = e.message
            }
            setBusy(false)
        }
    }

    /** The next three days, roughly as the display shows them. */
    private fun showDays(out: Packed) {
        val today = LocalDate.now().toString()
        val dayMsgs = out.lines.map { JSONObject(it) }.filter { it.getString("type") == "day" }
        val start = dayMsgs.indexOfFirst { it.getString("date") == today }.coerceAtLeast(0)
        val sb = StringBuilder()
        for (d in dayMsgs.drop(start).take(3)) {
            sb.append(d.getString("long")).append('\n')
            val evs = d.getJSONArray("events")
            if (evs.length() == 0) sb.append("  Nothing scheduled\n")
            for (i in 0 until evs.length()) {
                val ev = evs.getJSONObject(i)
                sb.append(ev.getString("time").padStart(8)).append("  ").append(ev.getString("title"))
                val where = ev.getString("where")
                if (where.isNotEmpty()) sb.append(" (").append(where).append(')')
                sb.append('\n')
            }
            sb.append('\n')
        }
        days.text = sb.toString().trimEnd()
    }
}
