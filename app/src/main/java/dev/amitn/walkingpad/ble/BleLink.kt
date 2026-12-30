package dev.amitn.walkingpad.ble

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import dev.amitn.walkingpad.protocol.ClassicProtocol
import dev.amitn.walkingpad.protocol.PadProtocol
import dev.amitn.walkingpad.protocol.PropsProtocol
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.withTimeoutOrNull
import java.util.UUID

data class FoundDevice(
    val address: String,
    val name: String,
    val rssi: Int,
    val likelyPad: Boolean,
)

val blePermissions: Array<String> =
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
        arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
    } else {
        arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
    }

fun hasBlePermissions(context: Context): Boolean =
    blePermissions.all { context.checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED }

/**
 * Scanning, connecting and raw reads/writes. Everything here runs on the main thread: scan
 * results arrive there by default and GATT callbacks are routed there with [handler].
 */
@SuppressLint("MissingPermission") // The controller only calls in once hasBlePermissions() is true.
class BleLink(context: Context, private val events: Events) {

    interface Events {
        fun onFound(device: FoundDevice)
        fun onScanFailed(errorCode: Int)
        fun onConnected(protocol: PadProtocol)
        fun onDisconnected(reason: String)
        fun onData(data: ByteArray)
        fun log(line: String)
    }

    private val appContext = context.applicationContext
    private val handler = Handler(Looper.getMainLooper())
    private val adapter: BluetoothAdapter? =
        appContext.getSystemService(BluetoothManager::class.java)?.adapter

    private var scanning = false
    private var gatt: BluetoothGatt? = null
    private var deviceName = ""
    private var writeChar: BluetoothGattCharacteristic? = null
    private var writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
    private var writeAck: CompletableDeferred<Boolean>? = null
    private var pending: PadProtocol? = null
    private var ready = false
    private var attempt = 1

    val bluetoothOn: Boolean get() = adapter?.isEnabled == true

    // ---- scanning ----

    fun startScan(): Boolean {
        val scanner = adapter?.bluetoothLeScanner ?: return false
        if (scanning) return true
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        return try {
            scanner.startScan(null, settings, scanCallback)
            scanning = true
            true
        } catch (e: RuntimeException) {
            events.log("Scan failed to start: ${e.message}")
            false
        }
    }

    fun stopScan() {
        if (!scanning) return
        scanning = false
        try {
            adapter?.bluetoothLeScanner?.stopScan(scanCallback)
        } catch (e: RuntimeException) {
            events.log("Scan failed to stop: ${e.message}")
        }
    }

    private val scanCallback = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            val record = result.scanRecord
            val name = record?.deviceName ?: result.device.name
            val advertisesPad = record?.serviceUuids.orEmpty().any {
                val uuid = it.uuid.toString()
                uuid.isShort("fe00") || uuid.isShort("1234")
            }
            if (name.isNullOrBlank() && !advertisesPad) return
            events.onFound(
                FoundDevice(
                    address = result.device.address,
                    name = if (name.isNullOrBlank()) "Unnamed pad" else name,
                    rssi = result.rssi,
                    likelyPad = advertisesPad || looksLikePad(name.orEmpty()),
                ),
            )
        }

        override fun onScanFailed(errorCode: Int) {
            scanning = false
            events.onScanFailed(errorCode)
        }
    }

    // ---- connection ----

    fun connect(address: String, name: String) {
        stopScan()
        closeGatt()
        val device = try {
            adapter?.getRemoteDevice(address)
        } catch (e: IllegalArgumentException) {
            null
        }
        if (device == null) {
            events.onDisconnected("Bluetooth is unavailable")
            return
        }
        deviceName = name
        attempt = 1
        open(device)
    }

    /** Drops the link without reporting back; the caller already knows. */
    fun disconnect() = closeGatt()

    private fun open(device: BluetoothDevice) {
        gatt = device.connectGatt(
            appContext, false, gattCallback, BluetoothDevice.TRANSPORT_LE, BluetoothDevice.PHY_LE_1M_MASK, handler,
        )
        if (gatt == null) {
            events.onDisconnected("Could not open a Bluetooth connection")
            return
        }
        handler.postDelayed({ if (!ready) attemptFailed("Connection timed out") }, CONNECT_TIMEOUT_MS)
    }

    /** Android's first connect to a peripheral often fails with status 133, so try a few times. */
    private fun attemptFailed(reason: String) {
        val device = gatt?.device
        closeGatt()
        if (device != null && attempt < MAX_ATTEMPTS) {
            attempt++
            events.log("$reason, retrying ($attempt of $MAX_ATTEMPTS)")
            handler.postDelayed({ open(device) }, 700)
        } else {
            events.onDisconnected(reason)
        }
    }

    private fun giveUp(reason: String) {
        closeGatt()
        events.onDisconnected(reason)
    }

    private fun closeGatt() {
        handler.removeCallbacksAndMessages(null)
        gatt?.let {
            it.disconnect()
            it.close()
        }
        gatt = null
        writeChar = null
        pending = null
        ready = false
        writeAck?.complete(false)
        writeAck = null
    }

    private val gattCallback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (g !== gatt) return
            if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                events.log("Link up, discovering services")
                handler.postDelayed({ if (g === gatt && !g.discoverServices()) attemptFailed("Service discovery did not start") }, 300)
            } else if (ready) {
                giveUp("Connection lost (status $status)")
            } else {
                attemptFailed("Could not connect (status $status)")
            }
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            if (g !== gatt) return
            if (status != BluetoothGatt.GATT_SUCCESS) {
                attemptFailed("Service discovery failed (status $status)")
                return
            }
            for (service in g.services) {
                val chars = service.characteristics.joinToString(", ") { it.uuid.shortName() }
                events.log("Service ${service.uuid.shortName()}: $chars")
            }
            val all = g.services.flatMap { it.characteristics }
            fun find(short: String) = all.firstOrNull { it.uuid.toString().isShort(short) }

            fun candidate(protocol: PadProtocol, notify: String, write: String): Candidate? {
                return Candidate(protocol, find(notify) ?: return null, find(write) ?: return null)
            }
            val classic = candidate(ClassicProtocol(), notify = "fe01", write = "fe02")
            val props = candidate(PropsProtocol(), notify = "fed8", write = "fed7")
            val choice = if (prefersProps(deviceName)) props ?: classic else classic ?: props
            if (choice == null) {
                val ftms = g.services.any { it.uuid.toString().isShort("1826") }
                giveUp(
                    if (ftms) "This pad speaks FTMS, which this app does not support yet"
                    else "No WalkingPad service found on this device",
                )
                return
            }

            val (protocol, notifyChar, write) = choice
            pending = protocol
            writeChar = write
            val noResponse = BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE
            val withResponse = BluetoothGattCharacteristic.PROPERTY_WRITE
            val useNoResponse =
                if (protocol.writeWithoutResponse) write.properties and noResponse != 0
                else write.properties and withResponse == 0
            writeType =
                if (useNoResponse) BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
                else BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
            events.log("Using ${protocol.name}, write ${if (useNoResponse) "without" else "with"} response")

            g.setCharacteristicNotification(notifyChar, true)
            val cccd = notifyChar.getDescriptor(CCCD)
            if (cccd == null) {
                events.log("No notification descriptor, continuing anyway")
                becomeReady()
                return
            }
            val indicate = notifyChar.properties and BluetoothGattCharacteristic.PROPERTY_NOTIFY == 0
            val value =
                if (indicate) BluetoothGattDescriptor.ENABLE_INDICATION_VALUE
                else BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            val started = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                g.writeDescriptor(cccd, value) == BluetoothStatusCodes.SUCCESS
            } else {
                @Suppress("DEPRECATION")
                cccd.value = value
                @Suppress("DEPRECATION")
                g.writeDescriptor(cccd)
            }
            if (!started) attemptFailed("Could not enable notifications")
        }

        override fun onDescriptorWrite(g: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
            if (g !== gatt || ready) return
            if (status != BluetoothGatt.GATT_SUCCESS) events.log("Enabling notifications returned status $status")
            becomeReady()
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, status: Int) {
            if (g !== gatt) return
            writeAck?.complete(status == BluetoothGatt.GATT_SUCCESS)
        }

        // Android 13 and later call this overload.
        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray) {
            if (g === gatt) events.onData(value)
        }

        // Android 12 and earlier call this one.
        @Suppress("OVERRIDE_DEPRECATION", "DEPRECATION")
        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
            if (g === gatt) characteristic.value?.let { events.onData(it.copyOf()) }
        }
    }

    private data class Candidate(
        val protocol: PadProtocol,
        val notify: BluetoothGattCharacteristic,
        val write: BluetoothGattCharacteristic,
    )

    private fun becomeReady() {
        val protocol = pending ?: return
        pending = null
        ready = true
        events.onConnected(protocol)
    }

    // ---- writing ----

    /** Writes one packet and waits for the stack to confirm it left, which Android requires between writes. */
    suspend fun write(bytes: ByteArray): Boolean {
        val g = gatt ?: return false
        val characteristic = writeChar ?: return false
        if (!ready) return false
        val ack = CompletableDeferred<Boolean>()
        writeAck = ack
        val started = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            g.writeCharacteristic(characteristic, bytes, writeType) == BluetoothStatusCodes.SUCCESS
        } else {
            @Suppress("DEPRECATION")
            characteristic.writeType = writeType
            @Suppress("DEPRECATION")
            characteristic.value = bytes
            @Suppress("DEPRECATION")
            g.writeCharacteristic(characteristic)
        }
        if (!started) {
            if (writeAck === ack) writeAck = null
            return false
        }
        val confirmed = withTimeoutOrNull(WRITE_TIMEOUT_MS) { ack.await() } ?: false
        if (writeAck === ack) writeAck = null
        return confirmed
    }

    companion object {
        private const val MAX_ATTEMPTS = 3
        private const val CONNECT_TIMEOUT_MS = 15_000L
        private const val WRITE_TIMEOUT_MS = 2_000L
        private const val BASE_SUFFIX = "-0000-1000-8000-00805f9b34fb"
        private val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

        /** True for the Bluetooth base UUID carrying [short], whatever its top 16 bits are (some models use 0001xxxx). */
        private fun String.isShort(short: String) = length == 36 && substring(4) == short + BASE_SUFFIX

        private fun UUID.shortName(): String {
            val text = toString()
            return if (text.endsWith(BASE_SUFFIX)) text.substring(0, 8).trimStart('0').ifEmpty { "0" } else text
        }

        fun looksLikePad(name: String): Boolean {
            val upper = name.uppercase()
            return upper.startsWith("KS-") || upper.startsWith("KINGSMITH") ||
                upper.startsWith("R1 PRO") || upper.contains("WALKINGPAD")
        }

        /** Names the QZ project maps to the text protocol; used only if a pad exposes both services. */
        fun prefersProps(name: String): Boolean {
            val upper = name.uppercase()
            return upper.startsWith("KS-R1AC") || upper.startsWith("KS-HC-R1A")
        }
    }
}
