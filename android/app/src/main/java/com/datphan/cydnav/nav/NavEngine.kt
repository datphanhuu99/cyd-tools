package com.datphan.cydnav.nav

import android.location.Location
import android.util.Log
import com.datphan.cydnav.core.ble.BleLink
import com.datphan.cydnav.core.ble.Incoming
import com.datphan.cydnav.core.ble.LinkState
import com.datphan.cydnav.core.ble.Messages
import com.datphan.cydnav.core.ble.Pt
import com.datphan.cydnav.core.geo.Geo
import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.core.geo.Projection
import com.datphan.cydnav.feature.map.OsmWay
import com.datphan.cydnav.feature.map.Overpass
import com.datphan.cydnav.feature.map.Scene
import com.datphan.cydnav.feature.map.SceneBuilder
import com.datphan.cydnav.feature.route.Kind
import com.datphan.cydnav.feature.route.OffRouteDetector
import com.datphan.cydnav.feature.route.Osrm
import com.datphan.cydnav.feature.route.Progress
import com.datphan.cydnav.feature.route.RouteTracker
import com.datphan.cydnav.feature.search.Place
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * Điều phối: vị trí → bản đồ (Overpass, cache theo anchor) → lộ trình (OSRM) → bản tin BLE.
 * Chạy trong NavService; mọi trạng thái đẩy ra [NavHub].
 */
class NavEngine(
    private val scope: CoroutineScope,
    private val link: BleLink,
    private val settings: Settings,
) {
    private val overpass = Overpass()
    private val osrm = Osrm({ settings.osrmUrl }, { settings.profile })
    private val offRoute = OffRouteDetector()

    private var fix: Location? = null
    private var heading = 0.0
    private var zoom = 200
    private var anchorSeq = 0
    private var scene: Scene? = null
    private var routeLocal: List<Pt> = emptyList()
    private var tracker: RouteTracker? = null
    private var destination: Place? = null
    private var fetching: Job? = null
    private var routing: Job? = null
    private var lastOverpassAt = 0L
    private var lastFullSendAt = 0L
    private var lastManeuver: ByteArray? = null
    private var lastManeuverAt = 0L

    /** Cache: lưu way thô theo tâm + bán kính đã tải; tái dùng nếu tâm mới nằm gọn trong vùng cũ. */
    private val cache = ArrayDeque<Triple<LatLon, Int, List<OsmWay>>>()

    fun start() {
        scope.launch { link.state.collect { onLink(it) } }
        scope.launch { link.incoming.collect { onIncoming(it) } }
        scope.launch {
            while (isActive) {
                tickPos()
                delay(500) // POS 2 Hz
            }
        }
    }

    fun setDestination(p: Place?) {
        destination = p
        tracker = null
        routeLocal = emptyList()
        lastManeuver = null
        NavHub.update { it.copy(destination = p, progress = null, route = emptyList()) }
        if (p == null) {
            link.send(Messages.clearRoute())
        } else {
            reroute()
        }
    }

    fun onLocation(l: Location) {
        fix = l
        if (l.hasBearing() && l.hasSpeed() && l.speed > 1.0f) heading = l.bearing.toDouble()
        NavHub.update { it.copy(accuracy = if (l.hasAccuracy()) l.accuracy.toDouble() else null) }
        ensureMap()
        if (tracker == null && destination != null && routing?.isActive != true) reroute()
        tracker?.let { tr ->
            val pr = tr.update(LatLon(l.latitude, l.longitude))
            NavHub.update { it.copy(progress = pr) }
            sendManeuver(pr)
            if (offRoute.check(pr.offRoute, System.currentTimeMillis())) reroute()
        }
    }

    private fun here(): LatLon? = fix?.let { LatLon(it.latitude, it.longitude) }

    private fun onLink(s: LinkState) {
        NavHub.update { it.copy(link = s) }
        if (s == LinkState.READY) sendAll()
    }

    private fun onIncoming(m: Incoming) {
        when (m) {
            is Incoming.Hello -> {
                zoom = m.zoom.takeIf { it > 0 } ?: zoom
                NavHub.update { it.copy(cydZoom = zoom) }
                if (System.currentTimeMillis() - lastFullSendAt > 2_000) sendAll()
                ensureMap()
            }

            is Incoming.Zoom -> {
                zoom = m.zoom
                NavHub.update { it.copy(cydZoom = zoom) }
                ensureMap()
            }

            is Incoming.AckMap -> {
                NavHub.update { it.copy(ackAnchor = m.anchor) }
            }
        }
    }

    /** Cần bản đồ mới khi chưa có, đi xa anchor > R/2, hoặc zoom cần bán kính lớn hơn. */
    private fun ensureMap() {
        val p = here() ?: return
        val r = SceneBuilder.radiusFor(zoom)
        val sc = scene
        val need = sc == null || sc.ways.isEmpty() || Geo.distance(sc.anchor, p) > sc.radius / 2.0 || r > sc.radius
        if (!need || fetching?.isActive == true) return
        if (sc != null && System.currentTimeMillis() - lastOverpassAt < 10_000) return
        fetching =
            scope.launch {
                val ways = loadWays(p, r)
                if (ways == null && sc != null) return@launch // lỗi mạng: giữ bản đồ cũ
                anchorSeq = (anchorSeq + 1) and 0xFFFF
                val built = withContext(Dispatchers.Default) { SceneBuilder.build(anchorSeq, p, r, ways ?: emptyList()) }
                scene = built
                routeLocal = tracker?.let { SceneBuilder.routeLocal(p, it.route.points) } ?: emptyList()
                NavHub.update { it.copy(scene = built, route = routeLocal) }
                sendScene()
                sendRoute()
            }
    }

    private suspend fun loadWays(
        p: LatLon,
        r: Int,
    ): List<OsmWay>? {
        cache.firstOrNull { (c, cr, _) -> Geo.distance(c, p) + r <= cr }?.let { return it.third }
        lastOverpassAt = System.currentTimeMillis()
        NavHub.update { it.copy(status = "Đang tải bản đồ…") }
        val fetchR = minOf(1200, r + 200) // tải dư một chút để tái dùng
        return try {
            val ways = withContext(Dispatchers.IO) { overpass.ways(p, fetchR) }
            cache.addFirst(Triple(p, fetchR, ways))
            while (cache.size > 4) cache.removeLast()
            NavHub.update { it.copy(status = null) }
            ways
        } catch (e: Exception) {
            Log.w(TAG, "overpass", e)
            NavHub.update { it.copy(status = "Lỗi tải bản đồ: ${e.message}") }
            null
        }
    }

    private fun reroute() {
        val from = here() ?: return
        val to = destination ?: return
        if (routing?.isActive == true) return
        routing =
            scope.launch {
                NavHub.update { it.copy(status = "Đang tìm đường…") }
                try {
                    val r = withContext(Dispatchers.IO) { osrm.route(from, to.pos) }
                    val tr = RouteTracker(r)
                    tracker = tr
                    routeLocal = scene?.let { SceneBuilder.routeLocal(it.anchor, r.points) } ?: emptyList()
                    lastManeuver = null
                    NavHub.update { it.copy(route = routeLocal, status = null) }
                    sendRoute()
                    fix?.let { onLocation(it) }
                } catch (e: Exception) {
                    Log.w(TAG, "osrm", e)
                    NavHub.update { it.copy(status = "Lỗi tìm đường: ${e.message}") }
                }
            }
    }

    private fun sendAll() {
        lastFullSendAt = System.currentTimeMillis()
        lastManeuver = null
        sendScene()
        sendRoute()
    }

    private fun sendScene() {
        val sc = scene ?: return
        link.send(Messages.mapBegin(sc.anchorId, sc.anchor.lat, sc.anchor.lon))
        sc.ways.forEach { link.send(Messages.way(sc.anchorId, it.cls, it.pts)) }
        link.send(Messages.mapEnd(sc.anchorId, sc.ways.size))
    }

    private fun sendRoute() {
        val sc = scene ?: return
        if (tracker == null) {
            link.send(Messages.clearRoute())
            return
        }
        Messages.routeParts(sc.anchorId, routeLocal).forEach { link.send(it) }
    }

    private fun sendManeuver(pr: Progress) {
        val arrived = pr.remain < 20
        val msg =
            Messages.maneuver(
                if (arrived) Kind.ARRIVE else pr.kind,
                if (arrived) 0.0 else pr.distToManeuver,
                pr.remain,
                pr.eta,
                pr.name,
            )
        val now = System.currentTimeMillis()
        val prev = lastManeuver
        if (prev != null && prev.contentEquals(msg) && now - lastManeuverAt < 5_000) return
        if (prev != null && now - lastManeuverAt < 1_000) return // tối đa 1 Hz
        lastManeuver = msg
        lastManeuverAt = now
        link.send(msg)
    }

    private fun tickPos() {
        val l = fix ?: return
        val sc = scene ?: return
        val p = Projection(sc.anchor).toXy(LatLon(l.latitude, l.longitude)).toPt()
        NavHub.update { it.copy(pos = p, heading = heading) }
        val acc = if (l.hasAccuracy()) l.accuracy.toDouble() else 0.0
        val speed = if (l.hasSpeed()) l.speed.toDouble() else 0.0
        link.sendPos(Messages.pos(sc.anchorId, p, heading, speed, acc))
    }

    companion object {
        private const val TAG = "NavEngine"
    }
}
