package com.datphan.cydnav.core.ble

/** Đóng gói `[seq u8][flags u8][payload]`; bit0 = đầu, bit1 = cuối. */
class Framer {
    private var seq = 0

    /** payload tối đa mỗi gói = MTU - 3 (ATT) - 2 (header). */
    fun frame(
        message: ByteArray,
        mtu: Int,
    ): List<ByteArray> {
        require(message.size <= Protocol.MAX_MESSAGE) { "bản tin > 4096 B" }
        val chunk = (mtu - 3 - 2).coerceAtLeast(1)
        val out = mutableListOf<ByteArray>()
        var off = 0
        do {
            val len = minOf(chunk, message.size - off)
            var flags = 0
            if (off == 0) flags = flags or 1
            if (off + len >= message.size) flags = flags or 2
            val pkt = ByteArray(2 + len)
            pkt[0] = seq.toByte()
            pkt[1] = flags.toByte()
            System.arraycopy(message, off, pkt, 2, len)
            out += pkt
            seq = (seq + 1) and 0xFF
            off += len
        } while (off < message.size)
        return out
    }
}

/** Ghép gói nhận được thành bản tin; bỏ bản tin khi seq nhảy cóc giữa chừng. */
class Deframer {
    private var buf: java.io.ByteArrayOutputStream? = null
    private var lastSeq = -1

    fun push(pkt: ByteArray): ByteArray? {
        if (pkt.size < 2) return null
        val seq = pkt[0].toInt() and 0xFF
        val flags = pkt[1].toInt()
        val inMiddle = buf != null
        if (flags and 1 != 0) {
            buf = java.io.ByteArrayOutputStream()
        } else if (!inMiddle || seq != ((lastSeq + 1) and 0xFF)) {
            buf = null
            lastSeq = seq
            return null
        }
        lastSeq = seq
        val b = buf ?: return null
        b.write(pkt, 2, pkt.size - 2)
        if (b.size() > Protocol.MAX_MESSAGE) {
            buf = null
            return null
        }
        if (flags and 2 != 0) {
            buf = null
            return b.toByteArray()
        }
        return null
    }
}
