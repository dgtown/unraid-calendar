package io.github.dgtown.calendarsender

import android.Manifest
import android.annotation.SuppressLint
import android.app.PendingIntent
import android.bluetooth.BluetoothManager
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.util.Log
import androidx.work.CoroutineWorker
import androidx.work.ExistingPeriodicWorkPolicy
import androidx.work.ExistingWorkPolicy
import androidx.work.OneTimeWorkRequestBuilder
import androidx.work.PeriodicWorkRequestBuilder
import androidx.work.WorkManager
import androidx.work.WorkerParameters
import io.github.dgtown.calendarsender.ble.Display
import java.util.concurrent.TimeUnit

/**
 * Sending in the background, two ways:
 *  - Android watches for the display's Bluetooth signal (a low-power scan it runs for us, even with
 *    the app closed) and wakes [NearbyReceiver] when it sees one; we send if the last send is old.
 *  - A periodic job also tries every so often, in case Android skipped a sighting.
 */
object Background {
    private const val TAG = "CalendarSender"
    private const val PERIODIC = "send-periodic"
    private const val NOW = "send-now"

    fun hasBluetoothPermission(context: Context) = listOf(
        Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT,
    ).all { context.checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED }

    /** Turns background sending on or off to match the settings. Safe to call any time. */
    fun apply(context: Context) {
        val s = Settings(context)
        val wm = WorkManager.getInstance(context)
        if (s.auto && hasBluetoothPermission(context)) {
            val every = maxOf(15, s.everyMinutes).toLong()
            wm.enqueueUniquePeriodicWork(
                PERIODIC, ExistingPeriodicWorkPolicy.UPDATE,
                PeriodicWorkRequestBuilder<SendWorker>(every, TimeUnit.MINUTES).build(),
            )
            watch(context, true)
        } else {
            wm.cancelUniqueWork(PERIODIC)
            watch(context, false)
        }
    }

    /** Sends soon if the last send is older than the chosen interval (and we didn't just try). */
    fun maybeSend(context: Context, why: String) {
        val s = Settings(context)
        if (!s.auto) return
        val now = System.currentTimeMillis()
        val due = now - s.lastSuccess >= s.everyMinutes * 60_000L - 60_000L
        val recentlyTried = now - s.lastAttempt < 5 * 60_000L
        if (!due || recentlyTried) return
        Log.i(TAG, "sending ($why)")
        WorkManager.getInstance(context).enqueueUniqueWork(
            NOW, ExistingWorkPolicy.KEEP, OneTimeWorkRequestBuilder<SendWorker>().build(),
        )
    }

    private fun watchIntent(context: Context): PendingIntent = PendingIntent.getBroadcast(
        context, 1, Intent(context, NearbyReceiver::class.java).setAction(NearbyReceiver.ACTION),
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE, // mutable: Android adds the results
    )

    @SuppressLint("MissingPermission")
    private fun watch(context: Context, on: Boolean) {
        val scanner = context.getSystemService(BluetoothManager::class.java)?.adapter?.bluetoothLeScanner ?: return
        try {
            scanner.stopScan(watchIntent(context))
            if (on) {
                // Best: the Bluetooth chip itself tells us once when a display shows up.
                val firstMatch = ScanSettings.Builder()
                    .setScanMode(ScanSettings.SCAN_MODE_LOW_POWER)
                    .setCallbackType(ScanSettings.CALLBACK_TYPE_FIRST_MATCH)
                    .build()
                val err = scanner.startScan(listOf(Display.scanFilter), firstMatch, watchIntent(context))
                if (err != 0) {
                    // Phones that can't do that: sightings in batches, at most once a minute.
                    val batched = ScanSettings.Builder()
                        .setScanMode(ScanSettings.SCAN_MODE_LOW_POWER)
                        .setReportDelay(60_000)
                        .build()
                    scanner.startScan(listOf(Display.scanFilter), batched, watchIntent(context))
                }
            }
        } catch (e: Exception) {
            Log.w(TAG, "couldn't watch for the display: ${e.message}")
        }
    }
}

class SendWorker(context: Context, params: WorkerParameters) : CoroutineWorker(context, params) {
    override suspend fun doWork(): Result {
        if (!Background.hasBluetoothPermission(applicationContext)) return Result.success()
        Sender.send(applicationContext, quiet = true)
        return Result.success() // try again at the next sighting or period, not right away
    }
}

/** Android tells us here when it sees a display. */
class NearbyReceiver : BroadcastReceiver() {
    companion object { const val ACTION = "io.github.dgtown.calendarsender.NEARBY" }

    override fun onReceive(context: Context, intent: Intent) {
        Background.maybeSend(context, "display seen")
    }
}

/** Starts watching again after the phone restarts or the app is updated. */
class StartReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        Background.apply(context)
    }
}
