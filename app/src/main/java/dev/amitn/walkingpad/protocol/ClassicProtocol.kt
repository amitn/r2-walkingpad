package dev.amitn.walkingpad.protocol

/**
 * The binary protocol on service 0xFE00 (notify 0xFE01, write 0xFE02), used by the WalkingPad
 * A1, R1 Pro, C2 and the R2 units that advertise as "WalkingPad", "KS-SC-BLR2C" or "KS-BLR...".
 *
 * Commands are `f7 a2 <cmd> <value> <sum> fd`, where sum is the low byte of a2 + cmd + value.
 * Status replies are `f8 a2 <belt> <speed> <mode> <time:3> <dist:3> <steps:3> ...`, big endian.
 *
 * Some pads (seen on KS-SC-BLR2C) also push changes unasked as `f8 b2 <length> <key> <value> ... <sum> fd`.
 * A push can share a 20 byte notification with a status reply, and the pad then cuts the reply short.
 */
class ClassicProtocol : PadProtocol {
    override val name = "WalkingPad FE00"
    override val pollIntervalMs = 1000L
    override val writeWithoutResponse = false

    private var lastKey = -1
    private var last: PadStatus? = null

    override fun handshake(): List<Command> = emptyList()

    override fun poll() = Command("status", listOf(frame(CMD_STATUS, 0)), gapMs = 350, quiet = true)

    override fun start(status: PadStatus?): List<Command> = buildList {
        // The belt only obeys speed commands in manual mode, and ignores "start" while in standby.
        if (status?.mode != PadMode.MANUAL) {
            add(Command("manual mode", listOf(frame(CMD_MODE, MODE_MANUAL)), gapMs = 1000))
        }
        add(Command("start belt", listOf(frame(CMD_START, 1))))
    }

    /** Speed 0 always means stop. The start command is a start/pause toggle, so it is only the fallback. */
    override fun stop() = Command("stop", listOf(frame(CMD_SPEED, 0)))

    override fun stopFallback() = Command("pause", listOf(frame(CMD_START, 1)))

    override fun setSpeed(tenths: Int) =
        Command("speed ${tenths / 10}.${tenths % 10}", listOf(frame(CMD_SPEED, tenths)))

    override fun onNotification(data: ByteArray, note: (String) -> Unit): PadStatus? {
        if (data.size >= 2 && data[0] == 0xF8.toByte() && data[1] == 0xB2.toByte()) return onPush(data, note)
        if (data.size < 14 || data[0] != 0xF8.toByte() || data[1] != 0xA2.toByte()) {
            note(data.toHex())
            return null
        }
        val state = data.u(2)
        val speed = data.u(3)
        val modeByte = data.u(4)

        // Time and distance tick every second, so only log when something else changed.
        val key = (state shl 16) or (speed shl 8) or modeByte
        if (key != lastKey) {
            lastKey = key
            note(data.toHex())
        }

        val belt = when {
            speed > 0 || state == 1 -> BeltState.RUNNING
            state == 5 || modeByte == MODE_STANDBY -> BeltState.STANDBY
            state == 0 -> BeltState.IDLE
            else -> BeltState.STARTING // countdown before the belt moves
        }
        return PadStatus(
            belt = belt,
            speedTenths = speed,
            mode = when (modeByte) {
                MODE_AUTO -> PadMode.AUTO
                MODE_MANUAL -> PadMode.MANUAL
                MODE_STANDBY -> PadMode.STANDBY
                else -> null
            },
            timeSec = data.int3(5),
            distanceM = data.int3(8) * 10,
            steps = data.int3(11),
        ).also { last = it }
    }

    /**
     * Uses the speed from a push so the display follows the belt between polls. Belt state changes are left
     * to the full status: a push only counts while the belt is known to be running, and never as a stop.
     */
    private fun onPush(data: ByteArray, note: (String) -> Unit): PadStatus? {
        val end = if (data.size > 2) 3 + data.u(2) else 0 // index of the checksum
        val valid = end > 3 && end + 1 < data.size && data[end + 1] == 0xFD.toByte() &&
            data.u(end) == ((1 until end).sumOf { data.u(it) } and 0xFF)
        if (!valid) {
            note(data.toHex())
            return null
        }
        var speed: Int? = null
        var i = 3
        while (i < end) {
            val key = data.u(i)
            val size = PUSH_VALUE_SIZES[key]
            if (size == null || i + size >= end) {
                note(data.toHex()) // a key not seen before
                break
            }
            if (key == PUSH_SPEED) speed = data.u(i + 1)
            i += 1 + size
        }
        val before = last
        if (speed == null || speed == 0 || before?.belt != BeltState.RUNNING) return null
        return before.copy(speedTenths = speed).also { last = it }
    }

    companion object {
        const val CMD_STATUS = 0
        const val CMD_SPEED = 1
        const val CMD_MODE = 2
        const val CMD_START = 4

        private const val PUSH_SPEED = 0x0C

        /**
         * Value sizes in bytes: distance, steps, probably calories, speed, time, probably cadence.
         * Key 0x09 (belt state) is left out on purpose so that it shows up in the log.
         */
        private val PUSH_VALUE_SIZES = mapOf(0x02 to 2, 0x0A to 2, 0x0B to 3, PUSH_SPEED to 1, 0x0D to 2, 0x0E to 1)

        const val MODE_AUTO = 0
        const val MODE_MANUAL = 1
        const val MODE_STANDBY = 2

        fun frame(cmd: Int, value: Int): ByteArray = byteArrayOf(
            0xF7.toByte(),
            0xA2.toByte(),
            cmd.toByte(),
            value.toByte(),
            ((0xA2 + cmd + value) and 0xFF).toByte(),
            0xFD.toByte(),
        )

        private fun ByteArray.u(i: Int) = this[i].toInt() and 0xFF
        private fun ByteArray.int3(i: Int) = (u(i) shl 16) or (u(i + 1) shl 8) or u(i + 2)
    }
}
