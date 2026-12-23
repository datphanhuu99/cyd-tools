package com.datphan.cydnav

import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.feature.map.HighwayClass
import com.datphan.cydnav.feature.map.Overpass
import com.datphan.cydnav.feature.map.SceneBuilder
import com.datphan.cydnav.feature.route.Kind
import com.datphan.cydnav.feature.route.OffRouteDetector
import com.datphan.cydnav.feature.route.Osrm
import com.datphan.cydnav.feature.route.RouteTracker
import com.datphan.cydnav.feature.search.Nominatim
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class DataTest {
    @Test fun maneuverMapping() {
        assertEquals(Kind.DEPART, Kind.fromOsrm("depart", "right"))
        assertEquals(Kind.ARRIVE, Kind.fromOsrm("arrive", null))
        assertEquals(Kind.LEFT, Kind.fromOsrm("turn", "left"))
        assertEquals(Kind.SHARP_RIGHT, Kind.fromOsrm("turn", "sharp right"))
        assertEquals(Kind.SLIGHT_LEFT, Kind.fromOsrm("end of road", "slight left"))
        assertEquals(Kind.UTURN, Kind.fromOsrm("continue", "uturn"))
        assertEquals(Kind.STRAIGHT, Kind.fromOsrm("new name", "straight"))
        assertEquals(Kind.ROUNDABOUT, Kind.fromOsrm("rotary", "right"))
        assertEquals(Kind.ROUNDABOUT, Kind.fromOsrm("exit roundabout", "left"))
        assertEquals(Kind.MERGE, Kind.fromOsrm("merge", "slight left"))
        assertEquals(Kind.SLIGHT_RIGHT, Kind.fromOsrm("off ramp", "slight right"))
        assertEquals(Kind.MERGE, Kind.fromOsrm("on ramp", "straight"))
    }

    private val osrmJson =
        """
        {"code":"Ok","routes":[{"geometry":"_izlhA~rlgdF_t`B?","distance":222.4,"duration":30,
         "legs":[{"steps":[
          {"name":"Đường Lê Lợi","distance":111.2,"duration":15,"maneuver":{"type":"depart","modifier":"right","location":[-120.2,38.5]}},
          {"name":"Hàng Bài","distance":111.2,"duration":15,"maneuver":{"type":"turn","modifier":"left","location":[-120.2,38.55]}},
          {"name":"","distance":0,"duration":0,"maneuver":{"type":"arrive","location":[-120.2,38.6]}}]}]}]}
        """.trimIndent()

    @Test fun osrmParseAndTrack() {
        val r = Osrm.parse(osrmJson)
        assertEquals(2, r.points.size)
        assertEquals(38.55, r.points[1].lat, 1e-9)
        assertEquals(listOf(Kind.DEPART, Kind.LEFT, Kind.ARRIVE), r.steps.map { it.kind })
        assertEquals("Duong Le Loi", r.steps[0].name)
        val t = RouteTracker(r)
        val pr = t.update(LatLon(38.51, -120.2001))
        assertEquals(Kind.LEFT, pr.kind)
        assertEquals("Hang Bai", pr.name)
        assertEquals(4448.0, pr.distToManeuver, 5.0)
        assertTrue(pr.offRoute in 5.0..12.0)
    }

    @Test fun offRoute() {
        val d = OffRouteDetector()
        assertFalse(d.check(50.0, 0))
        assertFalse(d.check(50.0, 4_000))
        assertTrue(d.check(50.0, 5_000))
        assertFalse(d.check(50.0, 11_000)) // giới hạn tần suất
        assertFalse(d.check(10.0, 12_000))
    }

    @Test fun overpassToWays() {
        val json =
            """
            {"elements":[
             {"type":"way","id":1,"tags":{"highway":"primary"},"geometry":[{"lat":10.0,"lon":106.0},{"lat":10.001,"lon":106.0}]},
             {"type":"way","id":2,"tags":{"highway":"trunk_link"},"geometry":[{"lat":10.0,"lon":106.0},{"lat":10.0,"lon":106.001}]},
             {"type":"way","id":3,"tags":{"highway":"construction"},"geometry":[{"lat":10.0,"lon":106.0},{"lat":10.0,"lon":106.001}]},
             {"type":"way","id":4,"tags":{"highway":"footway"},"geometry":[{"lat":10.0,"lon":106.0}]},
             {"type":"node","id":5}
            ]}
            """.trimIndent()
        val ways = Overpass.parse(json)
        assertEquals(listOf(1, 0), ways.map { it.cls })
        assertEquals(4, HighwayClass.of("living_street"))
        assertEquals(6, HighwayClass.of("steps"))
        assertNull(HighwayClass.of("proposed"))
        // hẻm/ngõ VN gắn service/footway có tên → cls 4
        assertEquals(4, HighwayClass.of("service", "Hẻm 51 Phan Đăng Lưu"))
        assertEquals(4, HighwayClass.of("footway", "Ngõ 12"))
        assertEquals(4, HighwayClass.of("service", "Kiet 7"))
        assertEquals(5, HighwayClass.of("service", "", "parking_aisle"))
        assertEquals(5, HighwayClass.of("service"))
        assertEquals(6, HighwayClass.of("footway", "Đường đi bộ"))
    }

    @Test fun sceneBudgetKeepsNearbyAlleys() {
        val a = LatLon(10.0, 106.0)

        fun zigAt(dLat: Double) = (0 until 400).map { LatLon(10.0 + dLat + (it % 2) * 0.0001, 106.0 - 0.0018 + it * 0.00001) }
        // 10 hẻm sát vị trí (cls 5, 4000 điểm) + 40 đường cls 4 ở xa: hẻm gần phải được giữ
        val near =
            (0 until 10).map {
                com.datphan.cydnav.feature.map
                    .OsmWay(5, zigAt(0.0))
            }
        val far =
            (0 until 40).map {
                com.datphan.cydnav.feature.map
                    .OsmWay(4, zigAt(0.003))
            }
        val s = SceneBuilder.build(3, a, 400, far + near)
        assertEquals(10 * 4, s.ways.count { it.cls == 5 }) // mỗi hẻm 400 điểm = 4 khúc
        assertTrue(s.ways.sumOf { it.pts.size } <= SceneBuilder.WAY_BUDGET)
    }

    @Test fun sceneBudgetAndChunks() {
        val a = LatLon(10.0, 106.0)
        // đường zigzag 400 điểm (không rút gọn được) → chia khúc ≤ 120
        val zig = (0 until 400).map { LatLon(10.0 + (it % 2) * 0.0001, 106.0 - 0.0018 + it * 0.00001) }
        val s =
            SceneBuilder.build(
                1,
                a,
                400,
                listOf(
                    com.datphan.cydnav.feature.map
                        .OsmWay(4, zig),
                ),
            )
        assertTrue(s.ways.all { it.pts.size <= 120 })
        assertEquals(4, s.ways.size)
        // vượt ngân sách → bỏ cls 6 trước
        val many =
            (0 until 60).map {
                com.datphan.cydnav.feature.map
                    .OsmWay(if (it < 30) 6 else 1, zig)
            }
        val s2 = SceneBuilder.build(2, a, 400, many)
        assertTrue(s2.ways.none { it.cls == 6 })
        assertTrue(s2.ways.sumOf { it.pts.size } <= SceneBuilder.WAY_BUDGET)
        assertEquals(400, SceneBuilder.radiusFor(100))
        assertEquals(1000, SceneBuilder.radiusFor(500))
        assertEquals(1200, SceneBuilder.radiusFor(800))
    }

    @Test fun coords() {
        assertEquals(LatLon(10.77, 106.7), Nominatim.parseCoords("10.77, 106.7"))
        assertNull(Nominatim.parseCoords("abc"))
        assertEquals(1, Nominatim.parse("""[{"display_name":"Chợ Bến Thành","lat":"10.77","lon":"106.69"}]""").size)
    }
}
