package dev.amitn.walkingpad

import android.content.Context
import android.os.SystemClock
import dev.amitn.walkingpad.ble.BleLink
import dev.amitn.walkingpad.ble.FoundDevice
import dev.amitn.walkingpad.protocol.BeltState
import dev.amitn.walkingpad.protocol.Command
import dev.amitn.walkingpad.protocol.PadProtocol
import dev.amitn.walkingpad.protocol.PadStatus
import dev.amitn.walkingpad.protocol.SPEED_MAX
import dev.amitn.walkingpad.protocol.SPEED_MIN
import dev.amitn.walkingpad.protocol.toHex
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

enum class Phase { IDLE, SCANNING, CONNECTING, CONNECTED }

data class UiState(
    val phase: Phase = Phase.IDLE,
    val bluetoothOff: Boolean = false,
    val deviceName: String? = null,
    val protocolName: String? = null,
    val lastAddress: String? = null,
    val devices: List<FoundDevice> = emptyList(),
    val status: PadStatus? = null,
    val targetTenths: Int = 20,
    val message: String? = null,
)

/**
 * Owns the connection and decides what gets sent to the pad. Lives on the main thread:
 * the UI, the BLE callbacks and the writer coroutine all run there, so no locking is needed.
 */
class PadController(context: Context, private val scope: CoroutineScope) : BleLink.Events {
    private val prefs = context.getSharedPreferences("pad", Context.MODE_PRIVATE)
    private val link = BleLink(context, this)
    private val clock = SimpleDateFormat("HH:mm:ss.SSS", Locale.US)

    private val _ui = MutableStateFlow(
        UiState(
            targetTenths = prefs.getInt(KEY_TARGET, 20).coerceIn(SPEED_MIN, SPEED_MAX),
            lastAddress = prefs.getString(KEY_ADDRESS, null),
        ),
    )
    val ui: StateFlow<UiState> = _ui.asStateFlow()

    private val _log = MutableStateFlow<List<String>>(emptyList())
    val log: StateFlow<List<String>> = _log.asStateFlow()

    private var protocol: PadProtocol? = null
    private var connecting: FoundDevice? = null
    private var autoConnect = true

    private val queue = ArrayDeque<Command>()
    private var pendingSpeed: Int? = null
    private var writer: Job? = null
    private var scanTimeout: Job? = null
    private var stopCheck: Job? = null

    /** Until this time, the first "running" status triggers sending the target speed. 0 when unarmed. */
    private var applyTargetUntil = 0L
    private var lastSpeedCommandAt = 0L
    private var speedRetries = 0
    private var steadySpeed = -1
    private var steadySince = 0L
    private var lastRx: String? = null
    private var lastStatusAt = 0L

    /** When Stop was pressed, while the belt is still slowing down. 0 otherwise. */
    private var stoppingSince = 0L

    private fun now() = SystemClock.elapsedRealtime()

    // ---- scanning and connecting ----

    fun scan() {
        if (_ui.value.phase != Phase.IDLE) return
        if (!link.bluetoothOn) {
            _ui.update { it.copy(bluetoothOff = true, message = null) }
            return
        }
        if (!link.startScan()) {
            _ui.update { it.copy(bluetoothOff = false, message = "Could not start a Bluetooth scan") }
            return
        }
        _ui.update { it.copy(phase = Phase.SCANNING, bluetoothOff = false, devices = emptyList(), message = null) }
        scanTimeout?.cancel()
        scanTimeout = scope.launch {
            delay(SCAN_MS)
            if (_ui.value.phase == Phase.SCANNING) {
                link.stopScan()
                _ui.update { it.copy(phase = Phase.IDLE) }
            }
        }
    }

    fun connect(device: FoundDevice) {
        if (_ui.value.phase == Phase.CONNECTING || _ui.value.phase == Phase.CONNECTED) return
        scanTimeout?.cancel()
        connecting = device
        _ui.update { it.copy(phase = Phase.CONNECTING, deviceName = device.name, status = null, message = null) }
        log("Connecting to ${device.name} (${device.address})")
        link.connect(device.address, device.name)
    }

    /** Leaves the belt as it is; only the Bluetooth link is dropped. */
    fun disconnect() {
        autoConnect = false
        scanTimeout?.cancel()
        link.stopScan()
        link.disconnect()
        endSession()
        log("Disconnected")
        _ui.update { it.copy(phase = Phase.IDLE, status = null, message = null) }
    }

    fun close() {
        link.stopScan()
        link.disconnect()
        endSession()
    }

    private fun endSession() {
        writer?.cancel()
        stopCheck?.cancel()
        protocol = null
        connecting = null
        queue.clear()
        pendingSpeed = null
        applyTargetUntil = 0
        speedRetries = 0
        steadySpeed = -1
        stoppingSince = 0
        lastStatusAt = 0
        lastRx = null
    }

    override fun onFound(device: FoundDevice) {
        if (_ui.value.phase != Phase.SCANNING) return
        val last = _ui.value.lastAddress
        _ui.update { state ->
            val others = state.devices.filterNot { it.address == device.address }
            val sorted = (others + device).sortedWith(
                compareByDescending<FoundDevice> { it.address == last }
                    .thenByDescending { it.likelyPad }
                    .thenBy { it.name.lowercase() },
            )
            state.copy(devices = sorted)
        }
        if (autoConnect && device.address == last) connect(device)
    }

    override fun onScanFailed(errorCode: Int) {
        log("Scan failed (code $errorCode)")
        scanTimeout?.cancel()
        if (_ui.value.phase == Phase.SCANNING) {
            _ui.update { it.copy(phase = Phase.IDLE, message = "Bluetooth scan failed (code $errorCode)") }
        }
    }

    override fun onConnected(protocol: PadProtocol) {
        val device = connecting
        if (device != null) {
            prefs.edit().putString(KEY_ADDRESS, device.address).apply()
        }
        autoConnect = true
        this.protocol = protocol
        log("Ready")
        _ui.update {
            it.copy(
                phase = Phase.CONNECTED,
                protocolName = protocol.name,
                lastAddress = device?.address ?: it.lastAddress,
                devices = emptyList(),
            )
        }
        startWriter(protocol)
    }

    override fun onDisconnected(reason: String) {
        endSession()
        log(reason)
        _ui.update { it.copy(phase = Phase.IDLE, status = null, message = reason) }
    }

    // ---- commands ----

    fun start() {
        val p = protocol ?: return
        stopCheck?.cancel()
        stoppingSince = 0
        queue.addAll(p.start(_ui.value.status))
        applyTargetUntil = now() + START_WINDOW_MS
        speedRetries = 1
    }

    fun stop() {
        val p = protocol ?: return
        // Anything still queued could restart the belt after the stop, so drop it.
        queue.clear()
        pendingSpeed = null
        applyTargetUntil = 0
        speedRetries = 0
        stoppingSince = now()
        queue.add(p.stop())

        val fallback = p.stopFallback() ?: return
        val speedAtStop = _ui.value.status?.speedTenths ?: 0
        stopCheck?.cancel()
        stopCheck = scope.launch {
            delay(STOP_CHECK_MS)
            // The fallback is a start/pause toggle, so on a stopped belt it would start it.
            // Only send it when a fresh status shows the belt moving and not slowing.
            val status = _ui.value.status ?: return@launch
            val fresh = now() - lastStatusAt <= FRESH_MS
            if (protocol === p && fresh && status.speedTenths >= maxOf(speedAtStop, 1)) {
                log("Belt has not slowed, sending pause")
                queue.add(fallback)
            }
        }
    }

    fun nudge(deltaTenths: Int) = setTarget(_ui.value.targetTenths + deltaTenths)

    fun setTarget(tenths: Int) {
        val target = tenths.coerceIn(SPEED_MIN, SPEED_MAX)
        saveTarget(target)
        _ui.update { it.copy(targetTenths = target) }
        // While the belt is slowing after Stop, a speed command could set it going again.
        if (protocol != null && stoppingSince == 0L && _ui.value.status?.belt == BeltState.RUNNING) {
            pendingSpeed = target
            lastSpeedCommandAt = now()
            speedRetries = 1
        }
    }

    private fun saveTarget(target: Int) = prefs.edit().putInt(KEY_TARGET, target).apply()

    /**
     * The single place that writes to the pad. User commands go first, then the newest speed
     * (rapid taps collapse into one command), and a status poll fills the idle time.
     */
    private fun startWriter(p: PadProtocol) {
        writer?.cancel()
        writer = scope.launch {
            var stopSentEarly = false
            for (command in p.handshake()) {
                // Stop must not wait for the handshake. It stays queued and is sent again afterwards,
                // in case the pad ignores commands until the handshake is done. Repeating it is harmless.
                if (stoppingSince != 0L && !stopSentEarly) {
                    stopSentEarly = true
                    send(p.stop())
                }
                send(command)
            }
            var lastPoll = 0L
            while (isActive) {
                val command = queue.removeFirstOrNull()
                    ?: pendingSpeed?.let { speed ->
                        pendingSpeed = null
                        lastSpeedCommandAt = now()
                        p.setSpeed(speed)
                    }
                    ?: if (now() - lastPoll >= p.pollIntervalMs) p.poll().also { lastPoll = now() } else null
                if (command == null) delay(40) else send(command)
            }
        }
    }

    private suspend fun send(command: Command) {
        if (!command.quiet) log("TX ${command.label}: ${command.chunks.joinToString(" | ") { it.toHex() }}")
        for (chunk in command.chunks) {
            if (!link.write(chunk)) {
                log("Write failed: ${command.label}")
                break
            }
        }
        delay(command.gapMs)
    }

    // ---- status ----

    override fun onData(data: ByteArray) {
        val p = protocol ?: return
        val status = p.onNotification(data) { text ->
            if (text != lastRx) {
                lastRx = text
                log("RX $text")
            }
        } ?: return
        onStatus(status)
    }

    private fun onStatus(status: PadStatus) {
        val now = now()
        lastStatusAt = now
        val speed = status.speedTenths
        if (speed != steadySpeed) {
            steadySpeed = speed
            steadySince = now
        }
        if (stoppingSince != 0L) {
            // Done once the belt has stopped, or if it holds its speed because the stop was ignored.
            val stopped = speed == 0 && status.belt != BeltState.STARTING
            val ignored = speed > 0 && now - maxOf(steadySince, stoppingSince) >= STOP_IGNORED_MS
            if (stopped || ignored) stoppingSince = 0
        }
        var target = _ui.value.targetTenths
        val running = status.belt == BeltState.RUNNING
        if (speed == target) speedRetries = 0

        if (applyTargetUntil != 0L) {
            // We pressed Start: as soon as the belt is moving, bring it to the chosen speed.
            if (now > applyTargetUntil) {
                applyTargetUntil = 0
            } else if (running) {
                applyTargetUntil = 0
                if (speed != target) {
                    pendingSpeed = target
                    lastSpeedCommandAt = now
                }
            }
        } else if (running && pendingSpeed == null && speed != target &&
            now - steadySince >= STEADY_MS && now - lastSpeedCommandAt >= SETTLE_MS
        ) {
            // The belt has settled on a speed we did not ask for.
            if (speedRetries > 0) {
                // Our command was probably dropped; ask once more.
                speedRetries--
                pendingSpeed = target
                lastSpeedCommandAt = now
            } else if (speed in SPEED_MIN..SPEED_MAX) {
                // It was changed on the remote, or the pad capped it. Follow the pad.
                target = speed
                saveTarget(target)
            }
        }
        _ui.update { it.copy(status = status, targetTenths = target) }
    }

    override fun log(line: String) {
        val entry = "${clock.format(Date())} $line"
        _log.update { (it + entry).takeLast(LOG_LINES) }
    }

    private companion object {
        const val KEY_ADDRESS = "address"
        const val KEY_TARGET = "target"
        const val SCAN_MS = 20_000L
        const val START_WINDOW_MS = 20_000L
        const val STOP_CHECK_MS = 3_500L
        const val FRESH_MS = 2_000L
        const val STOP_IGNORED_MS = 6_000L
        const val STEADY_MS = 3_000L
        const val SETTLE_MS = 4_000L
        const val LOG_LINES = 400
    }
}
