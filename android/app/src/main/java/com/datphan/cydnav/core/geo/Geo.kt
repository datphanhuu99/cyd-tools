package com.datphan.cydnav.core.geo

import com.datphan.cydnav.core.ble.Pt
import kotlin.math.PI
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.roundToInt
import kotlin.math.sqrt

data class LatLon(
    val lat: Double,
    val lon: Double,
)

/** Toạ độ cục bộ theo mét (x Đông, y Bắc). */
data class Xy(
    val x: Double,
    val y: Double,
) {
    fun toPt(): Pt = Pt((x * 10).roundToInt(), (y * 10).roundToInt())
}

const val EARTH_R = 6_371_008.8

/** Phép chiếu equirectangular quanh anchor — đủ chính xác trong vài km. */
class Projection(
    val anchor: LatLon,
) {
    private val kx = EARTH_R * PI / 180.0 * cos(anchor.lat * PI / 180.0)
    private val ky = EARTH_R * PI / 180.0

    fun toXy(p: LatLon): Xy = Xy((p.lon - anchor.lon) * kx, (p.lat - anchor.lat) * ky)

    fun toLatLon(p: Xy): LatLon = LatLon(anchor.lat + p.y / ky, anchor.lon + p.x / kx)
}

object Geo {
    fun distance(
        a: LatLon,
        b: LatLon,
    ): Double {
        val p = Projection(a).toXy(b)
        return hypot(p.x, p.y)
    }

    /** Hướng a→b, độ, 0 = Bắc, theo chiều kim đồng hồ. */
    fun bearing(
        a: Xy,
        b: Xy,
    ): Double {
        val d = atan2(b.x - a.x, b.y - a.y) * 180.0 / PI
        return (d + 360.0) % 360.0
    }

    /** Khoảng cách điểm p tới đoạn ab, kèm tham số t ∈ [0,1]. */
    fun segDist(
        p: Xy,
        a: Xy,
        b: Xy,
    ): Pair<Double, Double> {
        val dx = b.x - a.x
        val dy = b.y - a.y
        val l2 = dx * dx + dy * dy
        val t = if (l2 == 0.0) 0.0 else (((p.x - a.x) * dx + (p.y - a.y) * dy) / l2).coerceIn(0.0, 1.0)
        return hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy)) to t
    }

    /** Douglas-Peucker (lặp, không đệ quy). */
    fun simplify(
        pts: List<Xy>,
        eps: Double,
    ): List<Xy> {
        if (pts.size < 3) return pts
        val keep = BooleanArray(pts.size)
        keep[0] = true
        keep[pts.lastIndex] = true
        val stack = ArrayDeque<IntArray>()
        stack.addLast(intArrayOf(0, pts.lastIndex))
        while (stack.isNotEmpty()) {
            val (s, e) = stack.removeLast().let { it[0] to it[1] }
            var maxD = -1.0
            var idx = -1
            for (i in s + 1 until e) {
                val d = segDist(pts[i], pts[s], pts[e]).first
                if (d > maxD) {
                    maxD = d
                    idx = i
                }
            }
            if (idx >= 0 && maxD > eps) {
                keep[idx] = true
                stack.addLast(intArrayOf(s, idx))
                stack.addLast(intArrayOf(idx, e))
            }
        }
        return pts.filterIndexed { i, _ -> keep[i] }
    }

    /** Giải mã polyline (precision 6 cho OSRM `polyline6`). */
    fun decodePolyline(
        s: String,
        precision: Int = 6,
    ): List<LatLon> {
        val factor = Math.pow(10.0, precision.toDouble())
        val out = ArrayList<LatLon>()
        var i = 0
        var lat = 0L
        var lon = 0L
        while (i < s.length) {
            for (k in 0..1) {
                var shift = 0
                var result = 0L
                var b: Int
                do {
                    b = s[i++].code - 63
                    result = result or ((b and 0x1F).toLong() shl shift)
                    shift += 5
                } while (b >= 0x20)
                val d = if (result and 1L != 0L) (result shr 1).inv() else result shr 1
                if (k == 0) lat += d else lon += d
            }
            out += LatLon(lat / factor, lon / factor)
        }
        return out
    }

    /** Cắt polyline theo hình tròn bán kính r quanh gốc: trả về các đoạn liên tục nằm trong. */
    fun clipToRadius(
        pts: List<Xy>,
        r: Double,
    ): List<List<Xy>> {
        val out = mutableListOf<List<Xy>>()
        var cur = mutableListOf<Xy>()

        fun inside(p: Xy) = p.x * p.x + p.y * p.y <= r * r
        for (i in pts.indices) {
            val p = pts[i]
            if (inside(p)) {
                if (cur.isEmpty() && i > 0) cur += edge(pts[i - 1], p, r)
                cur += p
            } else {
                if (cur.isNotEmpty()) {
                    cur += edge(pts[i - 1], p, r)
                    out += cur
                    cur = mutableListOf()
                } else if (i > 0) {
                    // đoạn có thể cắt ngang đường tròn dù 2 đầu nằm ngoài
                    crossing(pts[i - 1], p, r)?.let { out += it }
                }
            }
        }
        if (cur.size >= 2) out += cur
        return out.filter { it.size >= 2 }
    }

    /** Giao điểm đoạn a(trong)–b(ngoài) hoặc ngược lại với đường tròn. */
    private fun edge(
        a: Xy,
        b: Xy,
        r: Double,
    ): Xy {
        val ts = circleT(a, b, r)
        val t = ts.firstOrNull { it in 0.0..1.0 } ?: 0.0
        return Xy(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t)
    }

    private fun crossing(
        a: Xy,
        b: Xy,
        r: Double,
    ): List<Xy>? {
        val ts = circleT(a, b, r).filter { it in 0.0..1.0 }
        if (ts.size < 2) return null
        return ts.map { Xy(a.x + (b.x - a.x) * it, a.y + (b.y - a.y) * it) }
    }

    private fun circleT(
        a: Xy,
        b: Xy,
        r: Double,
    ): List<Double> {
        val dx = b.x - a.x
        val dy = b.y - a.y
        val qa = dx * dx + dy * dy
        if (qa == 0.0) return emptyList()
        val qb = 2 * (a.x * dx + a.y * dy)
        val qc = a.x * a.x + a.y * a.y - r * r
        val disc = qb * qb - 4 * qa * qc
        if (disc < 0) return emptyList()
        val sq = sqrt(disc)
        return listOf((-qb - sq) / (2 * qa), (-qb + sq) / (2 * qa)).sorted()
    }
}
