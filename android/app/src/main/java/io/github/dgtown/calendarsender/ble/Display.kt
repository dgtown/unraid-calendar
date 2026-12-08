package io.github.dgtown.calendarsender.ble

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.ParcelUuid
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.withTimeout
import java.util.UUID

/** The display's Bluetooth service (display/src/main.cpp, "Bluetooth"). Same as the phone page. */
object Display {
    const val NAME = "Calendar-Display"
    val SERVICE: UUID = UUID.fromString("6b3f0001-8c1e-4f4a-9a43-7d1c2a6c0de1")
    val RX: UUID = UUID.fromString("6b3f0002-8c1e-4f4a-9a43-7d1c2a6c0de1") // we write here
    val STATUS: UUID = UUID.fromString("6b3f0003-8c1e-4f4a-9a43-7d1c2a6c0de1") // the display answers here
    private val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    private const val CHUNK = 200

    val scanFilter: ScanFilter = ScanFilter.Builder().setServiceUuid(ParcelUuid(SERVICE)).build()

    class DisplayError(message: String) : Exception(message)

    fun explain(reply: String): String {
        val why = reply.replace(Regex("^error\\s*"), "")
        if (why == "locked") {
            return "The display knows a different phone. On the display, open setup (hold the screen 5 seconds, " +
                "let go), tick \"Let a different phone send\", Save, and send again."
        }
        return "The display said: $why."
    }

    /** Every display in range (they all advertise the same service), nearest first. */
    @SuppressLint("MissingPermission")
    suspend fun scan(context: Context, seconds: Long = 8): List<BluetoothDevice> {
        val adapter = context.getSystemService(BluetoothManager::class.java)?.adapter
            ?: throw DisplayError("This phone has no Bluetooth.")
        if (!adapter.isEnabled) throw DisplayError("Bluetooth is off.")
        val scanner = adapter.bluetoothLeScanner ?: throw DisplayError("Bluetooth is off.")
        val found = LinkedHashMap<String, Pair<BluetoothDevice, Int>>()
        val failed = CompletableDeferred<Int>()
        val cb = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                synchronized(found) { found[result.device.address] = result.device to result.rssi }
            }
            override fun onBatchScanResults(results: MutableList<ScanResult>) = results.forEach { onScanResult(0, it) }
            override fun onScanFailed(errorCode: Int) { failed.complete(errorCode) }
        }
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        scanner.startScan(listOf(scanFilter), settings, cb)
        try {
            for (i in 0 until seconds * 4) {
                if (failed.isCompleted) throw DisplayError("Bluetooth scan failed (${failed.getCompleted()}).")
                delay(250)
            }
        } finally {
            try { scanner.stopScan(cb) } catch (_: Exception) { /* Bluetooth went off */ }
        }
        return synchronized(found) { found.values.sortedByDescending { it.second }.map { it.first } }
    }

    /** Sends the lines to one display. Returns its final answer ("ok <days>"). */
    @SuppressLint("MissingPermission")
    suspend fun send(context: Context, device: BluetoothDevice, lines: List<String>, progress: (Int, Int) -> Unit = { _, _ -> }): String {
        val link = Link()
        val gatt = device.connectGatt(context, false, link, BluetoothDevice.TRANSPORT_LE)
            ?: throw DisplayError("Couldn't connect to the display.")
        try {
            withTimeout(20_000) { link.connected.await() }
            gatt.requestMtu(247)
            val mtu = withTimeout(5_000) { link.mtu.await() }
            val chunk = maxOf(20, minOf(CHUNK, mtu - 3))
            if (!gatt.discoverServices()) throw DisplayError("Couldn't read the display.")
            withTimeout(15_000) { link.services.await() }
            val svc = gatt.getService(SERVICE) ?: throw DisplayError("That isn't a calendar display.")
            val rx = svc.getCharacteristic(RX) ?: throw DisplayError("That isn't a calendar display.")
            val st = svc.getCharacteristic(STATUS) ?: throw DisplayError("That isn't a calendar display.")

            gatt.setCharacteristicNotification(st, true)
            val cccd = st.getDescriptor(CCCD)
            if (cccd != null) {
                link.op = CompletableDeferred()
                if (!writeDescriptor(gatt, cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)) {
                    throw DisplayError("Couldn't ask the display for answers.")
                }
                link.awaitOp("turn on answers")
            }

            suspend fun writeLine(line: String) {
                val data = (line + "\n").toByteArray(Charsets.UTF_8)
                var i = 0
                while (i < data.size) {
                    val part = data.copyOfRange(i, minOf(data.size, i + chunk))
                    link.op = CompletableDeferred()
                    var started: Boolean
                    var tries = 0
                    do {
                        if (link.lost) throw DisplayError("The display disconnected.")
                        started = writeCharacteristic(gatt, rx, part)
                        if (!started) delay(20) // the stack is still busy with the last write
                    } while (!started && ++tries < 50)
                    if (!started) throw DisplayError("Couldn't write to the display.")
                    link.awaitOp("send")
                    i += chunk
                }
            }

            suspend fun reply(ms: Long): String = try {
                withTimeout(ms) { link.replies.receive() }
            } catch (_: kotlinx.coroutines.TimeoutCancellationException) {
                throw DisplayError("The display didn't answer.")
            }

            writeLine(lines[0])
            val hello = reply(10_000)
            if (hello != "ready") throw DisplayError(explain(hello))
            val total = lines.size - 1
            for (i in 1..total) {
                writeLine(lines[i])
                progress(i, total)
            }
            val done = reply(15_000)
            if (!done.startsWith("ok")) throw DisplayError(explain(done))
            return done
        } catch (e: kotlinx.coroutines.TimeoutCancellationException) {
            throw DisplayError(if (!link.connected.isCompleted) "Couldn't connect to the display. Move closer and try again." else "The display stopped answering.")
        } finally {
            try { gatt.disconnect() } catch (_: Exception) { }
            delay(300)
            try { gatt.close() } catch (_: Exception) { }
        }
    }

    @SuppressLint("MissingPermission")
    @Suppress("DEPRECATION")
    private fun writeDescriptor(gatt: BluetoothGatt, d: BluetoothGattDescriptor, v: ByteArray): Boolean =
        if (Build.VERSION.SDK_INT >= 33) gatt.writeDescriptor(d, v) == BluetoothGatt.GATT_SUCCESS
        else { d.value = v; gatt.writeDescriptor(d) }

    @SuppressLint("MissingPermission")
    @Suppress("DEPRECATION")
    private fun writeCharacteristic(gatt: BluetoothGatt, c: BluetoothGattCharacteristic, v: ByteArray): Boolean =
        if (Build.VERSION.SDK_INT >= 33) {
            gatt.writeCharacteristic(c, v, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) == BluetoothGatt.GATT_SUCCESS
        } else {
            c.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
            c.value = v
            gatt.writeCharacteristic(c)
        }

    /** Turns the Bluetooth callbacks into things we can wait for. */
    private class Link : BluetoothGattCallback() {
        val connected = CompletableDeferred<Unit>()
        val mtu = CompletableDeferred<Int>()
        val services = CompletableDeferred<Unit>()
        val replies = Channel<String>(Channel.UNLIMITED)
        @Volatile var op: CompletableDeferred<Int> = CompletableDeferred()
        @Volatile var lost = false

        suspend fun awaitOp(what: String) {
            val status = withTimeout(10_000) { op.await() }
            if (status != BluetoothGatt.GATT_SUCCESS) throw DisplayError("Bluetooth error $status while trying to $what.")
        }

        override fun onConnectionStateChange(gatt: BluetoothGatt, status: Int, newState: Int) {
            if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                connected.complete(Unit)
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                lost = true
                val err = DisplayError(if (connected.isCompleted) "The display disconnected." else "Couldn't connect to the display ($status).")
                connected.completeExceptionally(err)
                mtu.completeExceptionally(err)
                services.completeExceptionally(err)
                op.completeExceptionally(err)
                replies.close(err)
            }
        }

        override fun onMtuChanged(gatt: BluetoothGatt, mtu: Int, status: Int) {
            this.mtu.complete(if (status == BluetoothGatt.GATT_SUCCESS) mtu else 23)
        }

        override fun onServicesDiscovered(gatt: BluetoothGatt, status: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS) services.complete(Unit)
            else services.completeExceptionally(DisplayError("Couldn't read the display ($status)."))
        }

        override fun onDescriptorWrite(gatt: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
            op.complete(status)
        }

        override fun onCharacteristicWrite(gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, status: Int) {
            op.complete(status)
        }

        override fun onCharacteristicChanged(gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray) {
            if (characteristic.uuid == STATUS) replies.trySend(String(value, Charsets.UTF_8))
        }

        @Deprecated("Android 12 calls this one")
        override fun onCharacteristicChanged(gatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
            @Suppress("DEPRECATION")
            val value = characteristic.value
            if (Build.VERSION.SDK_INT < 33 && characteristic.uuid == STATUS) replies.trySend(String(value ?: ByteArray(0), Charsets.UTF_8))
        }
    }
}
