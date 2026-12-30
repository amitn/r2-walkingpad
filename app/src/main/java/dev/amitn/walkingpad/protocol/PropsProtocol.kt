package dev.amitn.walkingpad.protocol

import java.io.ByteArrayOutputStream
import java.util.Base64
import kotlin.math.roundToInt

/**
 * The text protocol on service 0x1234 (write 0xFED7, notify 0xFED8), used by the R2 units that
 * advertise as "KS-R1AC..." or "KS-HC-R1A...".
 *
 * Each message is a line of text such as `props CurrentSpeed 3.5`. It is base64 encoded, every
 * base64 character is swapped through a fixed substitution table, a carriage return is appended,
 * and the result is written in 16 byte pieces. Replies come back the same way.
 */
class PropsProtocol(
    private val table: String = TABLE_R2,
    private val epochSeconds: () -> Long = { System.currentTimeMillis() / 1000 },
) : PadProtocol {
    override val name = "KingSmith props"
    override val pollIntervalMs = 3000L
    override val writeWithoutResponse = true

    private val rx = ByteArrayOutputStream()
    private val props = HashMap<String, Double>()

    override fun handshake(): List<Command> = listOf(
        "",
        "shake",
        "net",
        "get_dn",
        "get_pk",
        "time_posix ${epochSeconds()}",
        "version",
        GET_PROPS,
    ).map { Command("init \"$it\"", encode(it), gapMs = 300) }

    override fun poll() = Command("get props", encode(GET_PROPS), gapMs = 300, quiet = true)

    override fun start(status: PadStatus?): List<Command> = buildList {
        if (status?.mode != PadMode.MANUAL) add(text("props ControlMode 1"))
        add(text("props runState 1"))
    }

    override fun stop() = text("props runState 0")

    override fun stopFallback(): Command? = null

    override fun setSpeed(tenths: Int): Command {
        val value = if (tenths % 10 == 0) "${tenths / 10}" else "${tenths / 10}.${tenths % 10}"
        return text("props CurrentSpeed $value")
    }

    override fun onNotification(data: ByteArray, note: (String) -> Unit): PadStatus? {
        var status: PadStatus? = null
        for (byte in data) {
            if (byte != CR) {
                if (rx.size() >= MAX_LINE) rx.reset()
                rx.write(byte.toInt())
                continue
            }
            val line = rx.toByteArray()
            rx.reset()
            if (line.isEmpty()) continue
            val text = decode(line)
            if (text == null) {
                note("undecodable: " + String(line, Charsets.ISO_8859_1))
                continue
            }
            note(text)
            if (applyProps(text)) status = snapshot() ?: status
        }
        return status
    }

    fun encode(text: String): List<ByteArray> {
        val base64 = Base64.getEncoder().encodeToString(text.toByteArray(Charsets.UTF_8))
        val out = ByteArray(base64.length + 1)
        for (i in base64.indices) out[i] = table[PLAIN.indexOf(base64[i])].code.toByte()
        out[base64.length] = CR
        return out.asList().chunked(CHUNK) { it.toByteArray() }
    }

    /** Returns null when the line is not valid for this substitution table. */
    fun decode(line: ByteArray): String? {
        val base64 = StringBuilder(line.size)
        for (byte in line) {
            val index = table.indexOf((byte.toInt() and 0xFF).toChar())
            if (index < 0) return null
            base64.append(PLAIN[index])
        }
        return try {
            String(Base64.getDecoder().decode(base64.toString()), Charsets.UTF_8)
        } catch (e: IllegalArgumentException) {
            null
        }
    }

    private fun text(message: String) = Command(message, encode(message))

    /** Merges a `props key value key value ...` line into [props]. Returns false for other lines. */
    private fun applyProps(text: String): Boolean {
        val tokens = text.trim().split(Regex("\\s+"))
        if (tokens.firstOrNull() != "props") return false
        var i = 1
        while (i + 1 < tokens.size) {
            val key = tokens[i]
            if (key == "Error") break
            tokens[i + 1].toDoubleOrNull()?.let { props[key] = it }
            i += 2
        }
        return true
    }

    private fun snapshot(): PadStatus? {
        val speed = props["CurrentSpeed"]
        val run = props["runState"]?.toInt()
        val control = props["ControlMode"]?.toInt()
        if (speed == null && run == null && control == null) return null

        val tenths = ((speed ?: 0.0) * 10).roundToInt()
        val mode = when (control) {
            0 -> PadMode.AUTO
            1 -> PadMode.MANUAL
            2 -> PadMode.STANDBY
            else -> null
        }
        val belt = when {
            run == 1 || (run == null && tenths > 0) -> BeltState.RUNNING
            mode == PadMode.STANDBY -> BeltState.STANDBY
            else -> BeltState.IDLE
        }
        return PadStatus(
            belt = belt,
            speedTenths = tenths,
            mode = mode,
            timeSec = props["RunningTotalTime"]?.toInt(),
            distanceM = props["RunningDistance"]?.toInt(),
            steps = props["RunningSteps"]?.toInt(),
        )
    }

    companion object {
        const val PLAIN = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/="
        const val TABLE_R2 = "SaCw4FGHIJqLhN+P9RVTU/WcY6ObDdefgEijklmnopQrsBuvMxXz1yA2t5078KZ3="

        private const val GET_PROPS = "servers getProp 1 2 7 12 23 24 31"
        private const val CR: Byte = 0x0D
        private const val CHUNK = 16
        private const val MAX_LINE = 4096
    }
}
