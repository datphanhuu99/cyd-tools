package com.datphan.cydnav.feature.map

import com.datphan.cydnav.core.ble.Protocol
import com.datphan.cydnav.core.ble.Pt
import com.datphan.cydnav.core.geo.Geo
import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.core.geo.Projection
import com.datphan.cydnav.core.geo.Xy

data class LocalWay(
    val cls: Int,
    val pts: List<Pt>,
)

/** Cảnh cục bộ gửi cho CYD (cũng dùng để vẽ preview). */
data class Scene(
    val anchorId: Int,
    val anchor: LatLon,
    val radius: Int,
    val ways: List<LocalWay>,
)

object SceneBuilder {
    const val WAY_BUDGET = 6000
    const val ROUTE_BUDGET = 2000

    /** Bán kính tải: ≥ 2 × zoom, ≥ 400 m, ≤ 1200 m. */
    fun radiusFor(zoom: Int): Int = (2 * zoom).coerceIn(400, 1200)

    fun build(
        anchorId: Int,
        anchor: LatLon,
        radius: Int,
        ways: List<OsmWay>,
        eps: Double = 1.5,
    ): Scene {
        val proj = Projection(anchor)
        val pieces = mutableListOf<Pair<Int, List<Xy>>>()
        for (w in ways) {
            val xy = w.points.map { proj.toXy(it) }
            for (seg in Geo.clipToRadius(xy, radius.toDouble())) {
                val s = Geo.simplify(seg, eps)
                if (s.size >= 2) pieces += w.cls to s
            }
        }
        // Ngân sách điểm: đường lớn (cls ≤ 3) luôn ưu tiên, còn lại ưu tiên đoạn GẦN vị trí nhất
        // (hẻm sát bên quan trọng hơn đường nhỏ ở rìa vùng), cùng khoảng cách thì lớp lớn trước.
        val kept =
            pieces.sortedWith(
                compareBy<Pair<Int, List<Xy>>>({ if (it.first <= 3) 0 else 1 }, { minDist(it.second) }, { it.first }),
            )
        val out = mutableListOf<LocalWay>()
        var total = 0
        for ((cls, pts) in kept) {
            if (total + pts.size > WAY_BUDGET) continue // bỏ cả đoạn, thử đoạn nhỏ hơn phía sau
            for (chunk in chunk(pts, Protocol.MAX_WAY_POINTS)) {
                total += chunk.size
                out += LocalWay(cls, chunk.map { it.toPt() })
            }
        }
        return Scene(anchorId, anchor, radius, out)
    }

    private fun minDist(pts: List<Xy>): Double = pts.minOf { Math.hypot(it.x, it.y) }

    /** Chia ≤ max điểm/khúc, các khúc liền nhau dùng chung điểm nối. */
    fun <T> chunk(
        pts: List<T>,
        max: Int,
    ): List<List<T>> {
        if (pts.size <= max) return listOf(pts)
        val out = mutableListOf<List<T>>()
        var i = 0
        while (i < pts.size - 1) {
            val end = minOf(pts.size, i + max)
            out += pts.subList(i, end)
            i = end - 1
        }
        return out
    }

    /** Lộ trình sang toạ độ anchor, rút gọn tăng dần tới khi ≤ 2000 điểm. */
    fun routeLocal(
        anchor: LatLon,
        route: List<LatLon>,
    ): List<Pt> {
        val proj = Projection(anchor)
        // giữ trong phạm vi int16 (±3276 m): cắt phần ngoài 3200 m
        val segs = Geo.clipToRadius(route.map { proj.toXy(it) }, 3200.0)
        val near = segs.firstOrNull() ?: return emptyList()
        var eps = 1.5
        var s = Geo.simplify(near, eps)
        while (s.size > ROUTE_BUDGET) {
            eps *= 2
            s = Geo.simplify(near, eps)
        }
        return s.map { it.toPt() }
    }
}
