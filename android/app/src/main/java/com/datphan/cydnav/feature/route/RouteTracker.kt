package com.datphan.cydnav.feature.route

import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.core.geo.Projection
import com.datphan.cydnav.core.geo.Xy
import kotlin.math.hypot

data class Progress(
    /** Khoảng cách tới tuyến (m). */
    val offRoute: Double,
    /** Quãng đã đi dọc tuyến (m). */
    val along: Double,
    val kind: Int,
    val name: String,
    val distToManeuver: Double,
    val remain: Double,
    val eta: Double,
)

/** Chiếu vị trí lên tuyến, tính khoảng cách tới điểm rẽ kế tiếp. Toạ độ tính quanh điểm đầu tuyến. */
class RouteTracker(
    val route: Route,
) {
    private val proj = Projection(route.points.first())
    private val xy = route.points.map { proj.toXy(it) }
    private val cum = DoubleArray(xy.size)
    private val stepAlong: DoubleArray
    private var lastSeg = 0

    init {
        for (i in 1 until xy.size) cum[i] = cum[i - 1] + hypot(xy[i].x - xy[i - 1].x, xy[i].y - xy[i - 1].y)
        var from = 0
        stepAlong =
            DoubleArray(route.steps.size) { k ->
                val p = proj.toXy(route.steps[k].location)
                var best = from
                var bestD = Double.MAX_VALUE
                for (i in from until xy.size) {
                    val d = hypot(xy[i].x - p.x, xy[i].y - p.y)
                    if (d < bestD) {
                        bestD = d
                        best = i
                    }
                }
                from = best
                cum[best]
            }
    }

    val length: Double get() = cum.last()

    fun update(pos: LatLon): Progress {
        val p = proj.toXy(pos)
        // ưu tiên tìm quanh đoạn trước để không nhảy sang nhánh tuyến song song
        var best = 0
        var bestD = Double.MAX_VALUE
        var bestT = 0.0
        for (i in 0 until xy.size - 1) {
            val (d, t) =
                com.datphan.cydnav.core.geo.Geo
                    .segDist(p, xy[i], xy[i + 1])
            val penal = if (i + 1 < lastSeg) d + 30 else d
            if (penal < bestD) {
                bestD = penal
                best = i
                bestT = t
            }
        }
        val dist =
            com.datphan.cydnav.core.geo.Geo
                .segDist(p, xy[best], xy.getOrElse(best + 1) { xy[best] })
                .first
        lastSeg = best
        val along = if (xy.size < 2) 0.0 else cum[best] + (cum[best + 1] - cum[best]) * bestT
        // bước kế tiếp: bước đầu tiên có vị trí > along (+5 m để vượt qua điểm vừa rẽ)
        val k = stepAlong.indexOfFirst { it > along + 5 }.let { if (it < 0) stepAlong.lastIndex else it }
        val step = route.steps.getOrNull(k)
        val remain = (length - along).coerceAtLeast(0.0)
        val eta = if (route.distance > 0) route.duration * remain / route.distance else 0.0
        return Progress(
            offRoute = dist,
            along = along,
            kind = step?.kind ?: Kind.STRAIGHT,
            name = step?.let { nameFor(k) } ?: "",
            distToManeuver = ((stepAlong.getOrNull(k) ?: length) - along).coerceAtLeast(0.0),
            remain = remain,
            eta = eta,
        )
    }

    /** Tên đường sau khi rẽ (tên bước k); bước tới nơi không có tên thì để trống. */
    private fun nameFor(k: Int): String = route.steps[k].name

    /** Điểm tuyến (lat/lon) — để chiếu sang anchor bản đồ. */
    fun pointsXy(): List<Xy> = xy
}

/** Phát hiện lệch tuyến: > 40 m liên tục > 5 s; giới hạn tần suất tính lại (≥ 15 s). */
class OffRouteDetector(
    private val thresholdM: Double = 40.0,
    private val holdMs: Long = 5_000,
    private val minGapMs: Long = 15_000,
) {
    private var since = -1L
    private var lastReroute = Long.MIN_VALUE / 2

    fun check(
        offRoute: Double,
        now: Long,
    ): Boolean {
        if (offRoute <= thresholdM) {
            since = -1
            return false
        }
        if (since < 0) since = now
        if (now - since >= holdMs && now - lastReroute >= minGapMs) {
            lastReroute = now
            since = -1
            return true
        }
        return false
    }
}
