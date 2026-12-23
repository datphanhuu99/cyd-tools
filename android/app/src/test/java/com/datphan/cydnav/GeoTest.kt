package com.datphan.cydnav

import com.datphan.cydnav.core.geo.Geo
import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.core.geo.Projection
import com.datphan.cydnav.core.geo.Xy
import com.datphan.cydnav.core.text.Ascii
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.hypot

class GeoTest {
    @Test fun projection() {
        val a = LatLon(10.0, 106.0)
        val pr = Projection(a)
        val north = pr.toXy(LatLon(10.001, 106.0))
        assertEquals(0.0, north.x, 1e-9)
        assertEquals(111.195, north.y, 0.01)
        val east = pr.toXy(LatLon(10.0, 106.001))
        assertEquals(111.195 * Math.cos(Math.toRadians(10.0)), east.x, 0.01)
        val back = pr.toLatLon(Xy(123.0, -456.0))
        val again = pr.toXy(back)
        assertEquals(123.0, again.x, 1e-6)
        assertEquals(-456.0, again.y, 1e-6)
        assertEquals(1234 to -57, Xy(123.4, -5.66).toPt().let { it.x to it.y })
    }

    @Test fun bearing() {
        assertEquals(90.0, Geo.bearing(Xy(0.0, 0.0), Xy(1.0, 0.0)), 1e-9)
        assertEquals(270.0, Geo.bearing(Xy(0.0, 0.0), Xy(-1.0, 0.0)), 1e-9)
    }

    @Test fun douglasPeucker() {
        val line = listOf(Xy(0.0, 0.0), Xy(10.0, 0.5), Xy(20.0, 0.0), Xy(20.0, 20.0), Xy(20.4, 30.0), Xy(20.0, 40.0))
        assertEquals(listOf(Xy(0.0, 0.0), Xy(20.0, 0.0), Xy(20.0, 40.0)), Geo.simplify(line, 1.0))
        assertEquals(2, Geo.simplify(listOf(Xy(0.0, 0.0), Xy(1.0, 0.1), Xy(2.0, 0.0)), 1.0).size)
    }

    @Test fun polyline6() {
        // Ví dụ chuẩn của Google (precision 5) cho cùng thuật toán
        val p5 = Geo.decodePolyline("_p~iF~ps|U_ulLnnqC_mqNvxq`@", 5)
        assertEquals(LatLon(38.5, -120.2), p5[0])
        assertEquals(40.7, p5[1].lat, 1e-9)
        assertEquals(-126.453, p5[2].lon, 1e-9)
        // precision 6: 38.5,-120.2 → giá trị × 1e6
        val p6 = Geo.decodePolyline("_izlhA~rlgdF", 6)
        assertEquals(38.5, p6[0].lat, 1e-9)
        assertEquals(-120.2, p6[0].lon, 1e-9)
    }

    @Test fun clipToRadius() {
        val line = listOf(Xy(-200.0, 0.0), Xy(200.0, 0.0))
        val c = Geo.clipToRadius(line, 100.0)
        assertEquals(1, c.size)
        assertEquals(-100.0, c[0].first().x, 1e-6)
        assertEquals(100.0, c[0].last().x, 1e-6)
        val inOut = Geo.clipToRadius(listOf(Xy(0.0, 0.0), Xy(50.0, 0.0), Xy(300.0, 0.0), Xy(400.0, 0.0)), 100.0)
        assertEquals(1, inOut.size)
        assertTrue(inOut[0].all { hypot(it.x, it.y) <= 100.0 + 1e-6 })
    }

    @Test fun stripDiacritics() {
        assertEquals("Duong Nguyen Thi Minh Khai", Ascii.strip("Đường Nguyễn Thị Minh Khai"))
        assertEquals("Ba Ria - Vung Tau, Ho Chi Minh", Ascii.strip("Bà Rịa - Vũng Tàu, Hồ Chí Minh"))
        assertEquals("dd DD", Ascii.strip("đđ ĐĐ"))
    }
}
