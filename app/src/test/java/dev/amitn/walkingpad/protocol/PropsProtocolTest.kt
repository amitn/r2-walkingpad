package dev.amitn.walkingpad.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class PropsProtocolTest {
    private val protocol = PropsProtocol(epochSeconds = { 1_700_000_000 })

    private fun wire(command: Command) = command.chunks.joinToString("") { String(it, Charsets.ISO_8859_1) }

    /** Encodes text the way the pad would, in pieces of [size] bytes. */
    private fun fromPad(text: String, size: Int = 20) =
        protocol.encode(text).flatMap { it.asList() }.chunked(size) { it.toByteArray() }

    @Test
    fun tableIsAPermutationOfTheBase64Alphabet() {
        assertEquals(PropsProtocol.PLAIN.length, PropsProtocol.TABLE_R2.length)
        assertEquals(PropsProtocol.PLAIN.toSet(), PropsProtocol.TABLE_R2.toSet())
    }

    @Test
    fun encodesKnownVector() {
        // base64("shake") = "c2hha2U=", substituted by hand through the table.
        assertEquals("DAEEOAU=\r", String(protocol.encode("shake").single(), Charsets.ISO_8859_1))
    }

    @Test
    fun emptyMessageIsJustTheTerminator() {
        assertEquals("\r", String(protocol.encode("").single(), Charsets.ISO_8859_1))
    }

    @Test
    fun splitsIntoSixteenByteWrites() {
        val chunks = protocol.setSpeed(35).chunks
        assertTrue(chunks.size > 1)
        assertTrue(chunks.dropLast(1).all { it.size == 16 })
        assertTrue(chunks.last().size in 1..16)
        assertEquals('\r'.code.toByte(), chunks.last().last())
    }

    @Test
    fun roundTripsThroughDecode() {
        val text = "props CurrentSpeed 3.5"
        val line = wire(protocol.setSpeed(35)).trimEnd('\r').toByteArray(Charsets.ISO_8859_1)
        assertEquals(text, protocol.decode(line))
    }

    @Test
    fun formatsWholeSpeedsWithoutDecimals() {
        val line = wire(protocol.setSpeed(30)).trimEnd('\r').toByteArray(Charsets.ISO_8859_1)
        assertEquals("props CurrentSpeed 3", protocol.decode(line))
    }

    @Test
    fun handshakeEndsByAskingForProps() {
        val labels = protocol.handshake().map { it.label }
        assertEquals("init \"\"", labels.first())
        assertEquals("init \"time_posix 1700000000\"", labels[5])
        assertEquals("init \"servers getProp 1 2 7 12 23 24 31\"", labels.last())
    }

    @Test
    fun reassemblesStatusSplitAcrossNotifications() {
        val pieces = fromPad("props ControlMode 1 runState 1 CurrentSpeed 3.5 RunningDistance 610 RunningTotalTime 754")
        assertTrue(pieces.size > 1)
        val notes = ArrayList<String>()
        val results = pieces.map { protocol.onNotification(it) { note -> notes += note } }

        assertTrue(results.dropLast(1).all { it == null })
        assertEquals(
            PadStatus(BeltState.RUNNING, 35, PadMode.MANUAL, timeSec = 754, distanceM = 610, steps = null),
            results.last(),
        )
        assertEquals(1, notes.size)
    }

    @Test
    fun keepsEarlierPropsWhenOnlyOneChanges() {
        fromPad("props ControlMode 1 runState 1 CurrentSpeed 3.5").forEach { protocol.onNotification(it) {} }
        val status = fromPad("props CurrentSpeed 4").map { protocol.onNotification(it) {} }.last()
        assertEquals(PadStatus(BeltState.RUNNING, 40, PadMode.MANUAL), status)
    }

    @Test
    fun stoppedAndStandbyStates() {
        val idle = fromPad("props ControlMode 1 runState 0 CurrentSpeed 0").map { protocol.onNotification(it) {} }.last()
        assertEquals(BeltState.IDLE, idle?.belt)
        val standby = fromPad("props ControlMode 2").map { protocol.onNotification(it) {} }.last()
        assertEquals(BeltState.STANDBY, standby?.belt)
    }

    @Test
    fun skipsStringValuesAndStopsAtError() {
        val status = fromPad("props mcu_version abc CurrentSpeed 2.5 Error ErrorCode -5000 runState 1")
            .map { protocol.onNotification(it) {} }.last()
        assertEquals(25, status?.speedTenths)
        assertEquals(BeltState.RUNNING, status?.belt) // no runState seen, so inferred from the speed
    }

    @Test
    fun nonPropsRepliesAreLoggedButGiveNoStatus() {
        val notes = ArrayList<String>()
        val results = fromPad("shake 00").map { protocol.onNotification(it) { note -> notes += note } }
        assertNull(results.last())
        assertEquals(listOf("shake 00"), notes)
    }

    @Test
    fun twoMessagesInOneNotificationAreBothHandled() {
        val both = (fromPad("net cloud", 64) + fromPad("props CurrentSpeed 1.5", 64))
            .flatMap { it.asList() }.toByteArray()
        val notes = ArrayList<String>()
        val status = protocol.onNotification(both) { notes += it }
        assertEquals(15, status?.speedTenths)
        assertEquals(listOf("net cloud", "props CurrentSpeed 1.5"), notes)
    }

    @Test
    fun bytesOutsideTheTableAreReportedNotCrashed() {
        val notes = ArrayList<String>()
        assertNull(protocol.onNotification("!!!!\r".toByteArray()) { notes += it })
        assertTrue(notes.single().startsWith("undecodable"))
    }
}
