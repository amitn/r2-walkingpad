package dev.amitn.walkingpad.protocol

/** Speeds are handled everywhere as tenths of km/h, the resolution the pad itself uses. */
const val SPEED_MIN = 5
const val SPEED_MAX = 120

enum class BeltState { STANDBY, IDLE, STARTING, RUNNING }

enum class PadMode { AUTO, MANUAL, STANDBY }

/** What the pad last reported about itself. */
data class PadStatus(
    val belt: BeltState,
    val speedTenths: Int,
    val mode: PadMode? = null,
    val timeSec: Int? = null,
    val distanceM: Int? = null,
    val steps: Int? = null,
)

/**
 * One logical command. Its [chunks] are written back to back as separate GATT writes,
 * then the writer stays silent for [gapMs] because the pad drops commands that arrive too fast.
 */
class Command(
    val label: String,
    val chunks: List<ByteArray>,
    val gapMs: Long = 500,
    /** Routine traffic that should stay out of the log. */
    val quiet: Boolean = false,
)

/**
 * A wire protocol spoken by one family of KingSmith pads. Implementations hold no Android
 * types so they can be unit tested on the JVM.
 */
interface PadProtocol {
    val name: String
    val pollIntervalMs: Long
    val writeWithoutResponse: Boolean

    /** Sent once, in order, right after notifications are enabled. */
    fun handshake(): List<Command>

    fun poll(): Command

    fun start(status: PadStatus?): List<Command>

    fun stop(): Command

    /** A second way to stop, used when the belt has not slowed after [stop]. Null if there is none. */
    fun stopFallback(): Command?

    fun setSpeed(tenths: Int): Command

    /**
     * Feeds one notification. Returns a status when the data completed a status message.
     * [note] receives text worth showing in the log.
     */
    fun onNotification(data: ByteArray, note: (String) -> Unit): PadStatus?
}

fun ByteArray.toHex(): String = joinToString(" ") { "%02x".format(it) }
