package dev.amitn.walkingpad.protocol

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/** Expected bytes are the literal packets from the QZ and ph4-walkingpad sources. */
class ClassicProtocolTest {
    private val protocol = ClassicProtocol()

    private fun bytes(vararg values: Int) = ByteArray(values.size) { values[it].toByte() }

    @Test
    fun pollMatchesReferencePacket() {
        assertArrayEquals(bytes(0xf7, 0xa2, 0x00, 0x00, 0xa2, 0xfd), protocol.poll().chunks.single())
    }

    @Test
    fun speedMatchesReferencePacket() {
        assertArrayEquals(bytes(0xf7, 0xa2, 0x01, 0x19, 0xbc, 0xfd), protocol.setSpeed(25).chunks.single())
    }

    @Test
    fun checksumWrapsAtOneByte() {
        // 0xa2 + 0x01 + 0x78 = 0x11b
        assertArrayEquals(bytes(0xf7, 0xa2, 0x01, 0x78, 0x1b, 0xfd), protocol.setSpeed(120).chunks.single())
    }

    @Test
    fun startFromStandbySwitchesToManualFirst() {
        val standby = PadStatus(BeltState.STANDBY, 0, PadMode.STANDBY)
        val commands = protocol.start(standby)
        assertEquals(2, commands.size)
        assertArrayEquals(bytes(0xf7, 0xa2, 0x02, 0x01, 0xa5, 0xfd), commands[0].chunks.single())
        assertArrayEquals(bytes(0xf7, 0xa2, 0x04, 0x01, 0xa7, 0xfd), commands[1].chunks.single())
    }

    @Test
    fun startInManualOnlySendsStart() {
        val idle = PadStatus(BeltState.IDLE, 0, PadMode.MANUAL)
        val commands = protocol.start(idle)
        assertArrayEquals(bytes(0xf7, 0xa2, 0x04, 0x01, 0xa7, 0xfd), commands.single().chunks.single())
    }

    @Test
    fun stopIsSpeedZero() {
        assertArrayEquals(bytes(0xf7, 0xa2, 0x01, 0x00, 0xa3, 0xfd), protocol.stop().chunks.single())
    }

    @Test
    fun parsesRunningStatus() {
        // belt 1, speed 3.5, manual, 754 s, 0.61 km, 1012 steps
        val packet = bytes(
            0xf8, 0xa2, 0x01, 0x23, 0x01,
            0x00, 0x02, 0xf2,
            0x00, 0x00, 0x3d,
            0x00, 0x03, 0xf4,
            0x23, 0x00, 0x00, 0x00, 0x00, 0xfd,
        )
        val status = protocol.onNotification(packet) {}
        assertEquals(
            PadStatus(BeltState.RUNNING, 35, PadMode.MANUAL, timeSec = 754, distanceM = 610, steps = 1012),
            status,
        )
    }

    @Test
    fun parsesStandbyAndCountdown() {
        fun packet(state: Int, speed: Int, mode: Int) =
            bytes(0xf8, 0xa2, state, speed, mode, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xfd)

        assertEquals(BeltState.STANDBY, protocol.onNotification(packet(5, 0, 2)) {}?.belt)
        assertEquals(BeltState.IDLE, protocol.onNotification(packet(0, 0, 1)) {}?.belt)
        assertEquals(BeltState.STARTING, protocol.onNotification(packet(3, 0, 1)) {}?.belt)
        assertEquals(BeltState.RUNNING, protocol.onNotification(packet(1, 0, 1)) {}?.belt)
    }

    // The packets below were captured from a KS-SC-BLR2C.

    private fun hex(text: String) = text.split(" ").map { it.toInt(16).toByte() }.toByteArray()

    private val running = hex("f8 a2 01 28 01 00 01 f0 00 00 55 00 02 36 28 00 00 00 72 fd")
    private val idle = hex("f8 a2 00 00 01 00 01 e6 00 00 54 00 02 2a 00 00 00 00 0a fd")
    private val countdown = hex("f8 a2 09 00 01 00 01 e6 00 00 54 00 02 2a 00 00 00 00 13 fd")

    @Test
    fun parsesCapturedStatus() {
        assertEquals(
            PadStatus(BeltState.RUNNING, 40, PadMode.MANUAL, timeSec = 496, distanceM = 850, steps = 566),
            protocol.onNotification(running) {},
        )
        assertEquals(BeltState.IDLE, protocol.onNotification(idle) {}?.belt)
        assertEquals(BeltState.STARTING, protocol.onNotification(countdown) {}?.belt)
    }

    @Test
    fun speedPushUpdatesOnlyTheSpeed() {
        val before = protocol.onNotification(running) {}
        assertEquals(before?.copy(speedTenths = 39), protocol.onNotification(hex("f8 b2 02 0c 27 e7 fd")) {})
    }

    @Test
    fun speedPushIsReadWhenACutOffStatusFollowsIt() {
        protocol.onNotification(running) {}
        val merged = hex("f8 b2 02 0c 1e de fd f8 a2 01 1e 01 00 01 e7 00 00 54 00 02")
        assertEquals(30, protocol.onNotification(merged) {}?.speedTenths)
    }

    @Test
    fun speedPushNeverChangesTheBeltState() {
        val push = hex("f8 b2 02 0c 08 c8 fd")
        assertNull(protocol.onNotification(push) {})
        protocol.onNotification(countdown) {}
        assertNull(protocol.onNotification(push) {})
        protocol.onNotification(running) {}
        assertNull(protocol.onNotification(hex("f8 b2 02 0c 00 c0 fd")) {})
    }

    @Test
    fun routinePushesGiveNoStatusAndStayOutOfTheLog() {
        protocol.onNotification(running) {}
        val notes = ArrayList<String>()
        for (push in listOf(
            "f8 b2 03 0d 01 e8 ab fd",
            "f8 b2 05 0a 02 30 0e 24 25 fd",
            "f8 b2 08 0d 01 f2 0a 02 3a 0e 48 56 fd",
            "f8 b2 07 02 00 55 0b 00 15 87 b7 fd f8 b2 05 0a 02 32 0e 33",
        )) assertNull(protocol.onNotification(hex(push)) { notes += it })
        assertEquals(emptyList<String>(), notes)
    }

    @Test
    fun unknownOrDamagedPushesAreLoggedNotUsed() {
        protocol.onNotification(running) {}
        val notes = ArrayList<String>()
        for (push in listOf("f8 b2 04 09 01 0c 04 d0 fd", "f8 b2 02 0c 27 e8 fd", "f8 b2 02 0c", "f8 b2", "f8 b2 00 b2 fd")) {
            assertNull(protocol.onNotification(hex(push)) { notes += it })
        }
        assertEquals(5, notes.size)
    }

    @Test
    fun ignoresOtherMessages() {
        assertNull(protocol.onNotification(bytes(0xf8, 0xa7, 0x00, 0x00, 0xfd)) {})
        assertNull(protocol.onNotification(ByteArray(0)) {})
    }
}
