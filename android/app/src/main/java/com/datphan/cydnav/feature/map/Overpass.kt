package com.datphan.cydnav.feature.map

import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.core.net.Http
import org.json.JSONObject

data class OsmWay(
    val cls: Int,
    val points: List<LatLon>,
)

object HighwayClass {
    /** Ánh xạ tag highway → cls theo docs/nav-protocol.md; null = bỏ qua. */
    fun of(tag: String): Int? =
        when (tag.removeSuffix("_link")) {
            "motorway", "trunk" -> 0
            "primary" -> 1
            "secondary" -> 2
            "tertiary" -> 3
            "residential", "unclassified", "living_street", "road" -> 4
            "service", "track" -> 5
            "footway", "path", "cycleway", "steps", "pedestrian" -> 6
            else -> null
        }
}

class Overpass(
    private val baseUrl: () -> String = { "https://overpass-api.de/api/interpreter" },
) {
    fun ways(
        center: LatLon,
        radiusM: Int,
    ): List<OsmWay> {
        val q =
            "[out:json][timeout:25];way(around:$radiusM,${center.lat},${center.lon})" +
                "[highway~\"^(motorway|trunk|primary|secondary|tertiary|unclassified|residential|living_street|road|" +
                "service|track|footway|path|cycleway|steps|pedestrian)(_link)?$\"];out geom;"
        return parse(Http.postForm(baseUrl(), "data=" + Http.enc(q)))
    }

    companion object {
        fun parse(json: String): List<OsmWay> {
            val els = JSONObject(json).optJSONArray("elements") ?: return emptyList()
            val out = mutableListOf<OsmWay>()
            for (i in 0 until els.length()) {
                val e = els.getJSONObject(i)
                if (e.optString("type") != "way") continue
                val cls = HighwayClass.of(e.optJSONObject("tags")?.optString("highway") ?: "") ?: continue
                val g = e.optJSONArray("geometry") ?: continue
                val pts =
                    (0 until g.length()).mapNotNull {
                        val p = g.optJSONObject(it) ?: return@mapNotNull null
                        LatLon(p.getDouble("lat"), p.getDouble("lon"))
                    }
                if (pts.size >= 2) out += OsmWay(cls, pts)
            }
            return out
        }
    }
}
