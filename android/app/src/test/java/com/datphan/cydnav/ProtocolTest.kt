package com.datphan.cydnav

import com.datphan.cydnav.core.ble.Deframer
import com.datphan.cydnav.core.ble.Framer
import com.datphan.cydnav.core.ble.Incoming
import com.datphan.cydnav.core.ble.Messages
import com.datphan.cydnav.core.ble.Pt
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

private fun hex(s: String): ByteArray =
    s
        .replace(" ", "")
        .chunked(2)
        .map { it.toInt(16).toByte() }
        .toByteArray()

class ProtocolTest {
    @Test fun mapBegin() {
        // anchor 0x0102, lat 10.7769 → 107769000 = 0x066C6CA8, lon -1.0 → -10000000 = 0xFF676980
        assertArrayEquals(hex("01 0201 A86C6C06 806967FF"), Messages.mapBegin(0x0102, 10.7769, -1.0))
    }

    @Test fun way() {
        assertArrayEquals(hex("02 0700 03 02 0A00 F6FF FF7F 0080"), Messages.way(7, 3, listOf(Pt(10, -10), Pt(40000, -40000))))
    }

    @Test fun mapEnd() = assertArrayEquals(hex("03 0700 2C01"), Messages.mapEnd(7, 300))

    @Test fun route() = assertArrayEquals(hex("04 0700 01 01 01 0100 0200"), Messages.route(7, 1, true, listOf(Pt(1, 2))))

    @Test fun routePartsSplitAndOverlap() {
        val pts = (0 until 450).map { Pt(it, 0) }
        val parts = Messages.routeParts(1, pts, 200)
        assertEquals(3, parts.size)
        assertEquals(listOf(0, 1, 2), parts.map { it[3].toInt() })
        assertEquals(listOf(0, 0, 1), parts.map { it[4].toInt() })
        assertEquals(listOf(200, 201, 51), parts.map { it[5].toInt() and 0xFF })
    }

    @Test fun pos() {
        // heading 90.5° → 905 = 0x0389, speed 1.5 m/s → 150, acc 7
        assertArrayEquals(hex("05 0100 6400 9CFF 8903 9600 07"), Messages.pos(1, Pt(100, -100), 90.5, 1.5, 7.9))
        assertArrayEquals(hex("05 0100 0000 0000 0B0E 0000 00"), Messages.pos(1, Pt(0, 0), -0.5, 0.0, 0.0))
    }

    @Test fun maneuver() {
        assertArrayEquals(
            hex("06 05 7B00 40E20100 3C00 4C65204C6F69"),
            Messages.maneuver(5, 123.4, 123456.0, 60.0, "Le Loi"),
        )
    }

    @Test fun clearRoute() = assertArrayEquals(hex("07"), Messages.clearRoute())

    @Test fun parseIncoming() {
        assertEquals(Incoming.Hello(1, 320, 240, 200), Incoming.parse(hex("81 01 4001 F000 C800")))
        assertEquals(Incoming.Zoom(500), Incoming.parse(hex("82 F401")))
        assertEquals(Incoming.AckMap(9), Incoming.parse(hex("83 0900")))
        assertNull(Incoming.parse(hex("82")))
    }
}

class FramingTest {
    @Test fun singlePacket() {
        val f = Framer()
        val p = f.frame(byteArrayOf(7), 247)
        assertEquals(1, p.size)
        assertArrayEquals(hex("00 03 07"), p[0])
        assertArrayEquals(hex("01 03 07"), f.frame(byteArrayOf(7), 247)[0])
    }

    @Test fun chunkingAndFlags() {
        val msg = ByteArray(500) { it.toByte() }
        val p = Framer().frame(msg, 247) // 242 B / gói
        assertEquals(listOf(244, 244, 18), p.map { it.size })
        assertEquals(listOf(1, 0, 2), p.map { it[1].toInt() })
        assertEquals(listOf(0, 1, 2), p.map { it[0].toInt() })
        val d = Deframer()
        assertNull(d.push(p[0]))
        assertNull(d.push(p[1]))
        assertArrayEquals(msg, d.push(p[2]))
    }

    @Test fun seqWraps() {
        val f = Framer()
        repeat(255) { f.frame(byteArrayOf(1), 23) }
        assertEquals(0xFF, f.frame(byteArrayOf(1), 23)[0][0].toInt() and 0xFF)
        assertEquals(0, f.frame(byteArrayOf(1), 23)[0][0].toInt())
    }

    @Test fun deframerDropsOnGap() {
        val p = Framer().frame(ByteArray(600), 247)
        val d = Deframer()
        d.push(p[0])
        assertNull(d.push(p[2])) // bỏ gói giữa → bỏ bản tin
        assertNull(d.push(p[1]))
    }
}
