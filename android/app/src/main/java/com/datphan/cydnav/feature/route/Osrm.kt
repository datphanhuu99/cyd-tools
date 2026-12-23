package com.datphan.cydnav.feature.route

import com.datphan.cydnav.core.geo.Geo
import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.core.net.Http
import com.datphan.cydnav.core.text.Ascii
import org.json.JSONObject
import java.io.IOException

/** Kind theo bảng MANEUVER trong docs/nav-protocol.md. */
object Kind {
    const val STRAIGHT = 0
    const val SLIGHT_LEFT = 1
    const val LEFT = 2
    const val SHARP_LEFT = 3
    const val SLIGHT_RIGHT = 4
    const val RIGHT = 5
    const val SHARP_RIGHT = 6
    const val UTURN = 7
    const val ROUNDABOUT = 8
    const val MERGE = 9
    const val ARRIVE = 10
    const val DEPART = 11

    fun fromOsrm(
        type: String,
        modifier: String?,
    ): Int =
        when (type) {
            "arrive" -> {
                ARRIVE
            }

            "depart" -> {
                DEPART
            }

            "roundabout", "rotary", "roundabout turn", "exit roundabout", "exit rotary" -> {
                ROUNDABOUT
            }

            "merge", "on ramp", "off ramp", "fork" -> {
                if (type == "merge" || modifier == null || modifier == "straight") MERGE else fromModifier(modifier)
            }

            else -> {
                fromModifier(modifier)
            }
        }

    private fun fromModifier(m: String?): Int =
        when (m) {
            "uturn" -> UTURN
            "sharp right" -> SHARP_RIGHT
            "right" -> RIGHT
            "slight right" -> SLIGHT_RIGHT
            "slight left" -> SLIGHT_LEFT
            "left" -> LEFT
            "sharp left" -> SHARP_LEFT
            else -> STRAIGHT
        }
}

data class Step(
    val kind: Int,
    val name: String,
    val location: LatLon,
    val distance: Double,
    val duration: Double,
)

data class Route(
    val points: List<LatLon>,
    val steps: List<Step>,
    val distance: Double,
    val duration: Double,
)

class Osrm(
    private val baseUrl: () -> String,
    private val profile: () -> String,
) {
    fun route(
        from: LatLon,
        to: LatLon,
    ): Route {
        val url =
            "${baseUrl().trimEnd('/')}/route/v1/${profile()}/" +
                "${from.lon},${from.lat};${to.lon},${to.lat}?overview=full&geometries=polyline6&steps=true"
        return parse(Http.get(url))
    }

    companion object {
        fun parse(json: String): Route {
            val o = JSONObject(json)
            if (o.optString("code") != "Ok") throw IOException("OSRM: ${o.optString("code")} ${o.optString("message")}")
            val r = o.getJSONArray("routes").getJSONObject(0)
            val steps = mutableListOf<Step>()
            val legs = r.getJSONArray("legs")
            for (l in 0 until legs.length()) {
                val ss = legs.getJSONObject(l).getJSONArray("steps")
                for (i in 0 until ss.length()) {
                    val s = ss.getJSONObject(i)
                    val m = s.getJSONObject("maneuver")
                    val loc = m.getJSONArray("location")
                    val name = s.optString("name").ifEmpty { s.optString("ref") }
                    steps +=
                        Step(
                            kind = Kind.fromOsrm(m.optString("type"), m.optString("modifier").ifEmpty { null }),
                            name = Ascii.strip(name),
                            location = LatLon(loc.getDouble(1), loc.getDouble(0)),
                            distance = s.optDouble("distance", 0.0),
                            duration = s.optDouble("duration", 0.0),
                        )
                }
            }
            return Route(Geo.decodePolyline(r.getString("geometry"), 6), steps, r.optDouble("distance"), r.optDouble("duration"))
        }
    }
}
