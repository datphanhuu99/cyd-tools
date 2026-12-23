package com.datphan.cydnav.core.ble

import java.io.ByteArrayOutputStream
import java.util.UUID

/** Hằng số + bộ mã hoá bản tin theo docs/nav-protocol.md (v1). Mọi số nguyên little-endian. */
object Protocol {
    val SERVICE: UUID = UUID.fromString("6e9a0001-5c1d-4f2b-9a3e-7c0d1a2b3c4d")
    val RX: UUID = UUID.fromString("6e9a0002-5c1d-4f2b-9a3e-7c0d1a2b3c4d")
    val TX: UUID = UUID.fromString("6e9a0003-5c1d-4f2b-9a3e-7c0d1a2b3c4d")
    val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    const val DEVICE_NAME = "CYD-Nav"
    const val MTU = 247
    const val MAX_MESSAGE = 4096
    const val MAX_WAY_POINTS = 120
    const val MAX_ROUTE_PART_POINTS = 255

    const val MAP_BEGIN = 0x01
    const val WAY = 0x02
    const val MAP_END = 0x03
    const val ROUTE = 0x04
    const val POS = 0x05
    const val MANEUVER = 0x06
    const val CLEAR_ROUTE = 0x07
    const val HELLO = 0x81
    const val ZOOM = 0x82
    const val ACK_MAP = 0x83
}

/** Bộ ghi little-endian nhỏ gọn. */
class LeWriter {
    private val out = ByteArrayOutputStream()

    fun u8(v: Int) = apply { out.write(v and 0xFF) }

    fun u16(v: Int) =
        apply {
            out.write(v and 0xFF)
            out.write((v shr 8) and 0xFF)
        }

    fun i16(v: Int) = u16(v.coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt()))

    fun i32(v: Int) =
        apply {
            for (s in 0 until 32 step 8) out.write((v shr s) and 0xFF)
        }

    fun u32(v: Long) = i32(v.toInt())

    fun bytes(b: ByteArray) = apply { out.write(b) }

    fun toByteArray(): ByteArray = out.toByteArray()
}

/** Điểm cục bộ theo dm (x Đông, y Bắc). */
data class Pt(
    val x: Int,
    val y: Int,
)

object Messages {
    fun mapBegin(
        anchor: Int,
        lat: Double,
        lon: Double,
    ): ByteArray =
        LeWriter()
            .u8(Protocol.MAP_BEGIN)
            .u16(anchor)
            .i32(Math.round(lat * 1e7).toInt())
            .i32(Math.round(lon * 1e7).toInt())
            .toByteArray()

    fun way(
        anchor: Int,
        cls: Int,
        pts: List<Pt>,
    ): ByteArray {
        require(pts.size <= Protocol.MAX_WAY_POINTS) { "way > 120 điểm" }
        val w =
            LeWriter()
                .u8(Protocol.WAY)
                .u16(anchor)
                .u8(cls)
                .u8(pts.size)
        pts.forEach { w.i16(it.x).i16(it.y) }
        return w.toByteArray()
    }

    fun mapEnd(
        anchor: Int,
        ways: Int,
    ): ByteArray =
        LeWriter()
            .u8(Protocol.MAP_END)
            .u16(anchor)
            .u16(ways)
            .toByteArray()

    fun route(
        anchor: Int,
        part: Int,
        last: Boolean,
        pts: List<Pt>,
    ): ByteArray {
        require(pts.size <= Protocol.MAX_ROUTE_PART_POINTS)
        val w =
            LeWriter()
                .u8(Protocol.ROUTE)
                .u16(anchor)
                .u8(part)
                .u8(if (last) 1 else 0)
                .u8(pts.size)
        pts.forEach { w.i16(it.x).i16(it.y) }
        return w.toByteArray()
    }

    /** Chia lộ trình thành nhiều part (part 0 xoá lộ trình cũ). Các part nối tiếp lặp lại điểm cuối để liền nét. */
    fun routeParts(
        anchor: Int,
        pts: List<Pt>,
        perPart: Int = 200,
    ): List<ByteArray> {
        if (pts.isEmpty()) return listOf(route(anchor, 0, true, emptyList()))
        val parts = mutableListOf<List<Pt>>()
        var i = 0
        while (i < pts.size) {
            val end = minOf(pts.size, i + perPart)
            parts += pts.subList(if (i == 0) 0 else i - 1, end)
            i = end
        }
        return parts.mapIndexed { idx, p -> route(anchor, idx, idx == parts.lastIndex, p) }
    }

    fun pos(
        anchor: Int,
        p: Pt,
        headingDeg: Double,
        speedMs: Double,
        accM: Double,
    ): ByteArray {
        val h = (((headingDeg % 360.0) + 360.0) % 360.0 * 10).toInt() % 3600
        return LeWriter()
            .u8(Protocol.POS)
            .u16(anchor)
            .i16(p.x)
            .i16(p.y)
            .u16(h)
            .u16((speedMs * 100).toInt().coerceIn(0, 0xFFFF))
            .u8(accM.toInt().coerceIn(0, 255))
            .toByteArray()
    }

    fun maneuver(
        kind: Int,
        distM: Double,
        remainM: Double,
        etaS: Double,
        name: String,
    ): ByteArray {
        val nameBytes = name.toByteArray(Charsets.UTF_8).let { if (it.size > 200) it.copyOf(200) else it }
        return LeWriter()
            .u8(Protocol.MANEUVER)
            .u8(kind)
            .u16(distM.toInt().coerceIn(0, 0xFFFF))
            .u32(remainM.toLong().coerceAtLeast(0))
            .u16(etaS.toInt().coerceIn(0, 0xFFFF))
            .bytes(nameBytes)
            .toByteArray()
    }

    fun clearRoute(): ByteArray = byteArrayOf(Protocol.CLEAR_ROUTE.toByte())
}

/** Bản tin CYD → điện thoại. */
sealed interface Incoming {
    data class Hello(
        val proto: Int,
        val w: Int,
        val h: Int,
        val zoom: Int,
    ) : Incoming

    data class Zoom(
        val zoom: Int,
    ) : Incoming

    data class AckMap(
        val anchor: Int,
    ) : Incoming

    companion object {
        private fun u16(
            b: ByteArray,
            o: Int,
        ) = (b[o].toInt() and 0xFF) or ((b[o + 1].toInt() and 0xFF) shl 8)

        fun parse(msg: ByteArray): Incoming? {
            if (msg.isEmpty()) return null
            return when (msg[0].toInt() and 0xFF) {
                Protocol.HELLO -> if (msg.size >= 8) Hello(msg[1].toInt() and 0xFF, u16(msg, 2), u16(msg, 4), u16(msg, 6)) else null
                Protocol.ZOOM -> if (msg.size >= 3) Zoom(u16(msg, 1)) else null
                Protocol.ACK_MAP -> if (msg.size >= 3) AckMap(u16(msg, 1)) else null
                else -> null
            }
        }
    }
}
