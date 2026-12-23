package com.datphan.cydnav.feature.map

import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.core.net.Http
import org.json.JSONObject

data class OsmWay(
    val cls: Int,
    val points: List<LatLon>,
)

object HighwayClass {
    /** Tên hẻm/ngõ ở VN: "Hẻm 51", "Ngõ 12", "Ngách 3", "Kiệt 7" (kể cả không dấu). */
    private val ALLEY = Regex("^(hẻm|hem|ngõ|ngo|ngách|ngach|kiệt|kiet)\\b", RegexOption.IGNORE_CASE)

    /** service phụ không phải lối đi (bãi xe, lối vào nhà) giữ lớp thấp. */
    private val MINOR_SERVICE = setOf("parking_aisle", "driveway", "drive-through")

    /**
     * Ánh xạ tag highway → cls theo docs/nav-protocol.md; null = bỏ qua.
     * Ở VN hẻm/ngõ thường được gắn `service` hoặc `footway`: nếu có tên hẻm/ngõ,
     * hoặc là `service` thường (không phải bãi xe/lối vào nhà) thì nâng lên cls 4
     * để không bị bỏ khi vượt ngân sách điểm.
     */
    fun of(
        tag: String,
        name: String = "",
        service: String = "",
    ): Int? {
        val base =
            when (tag.removeSuffix("_link")) {
                "motorway", "trunk" -> 0
                "primary" -> 1
                "secondary" -> 2
                "tertiary" -> 3
                "residential", "unclassified", "living_street", "road" -> 4
                "service", "track" -> 5
                "footway", "path", "cycleway", "steps", "pedestrian" -> 6
                else -> return null
            }
        if (base >= 5 && ALLEY.containsMatchIn(name.trim())) return 4
        if (tag == "service" && service.isEmpty() && name.isNotBlank()) return 4
        if (tag == "service" && service in MINOR_SERVICE) return 5
        return base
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
                val tags = e.optJSONObject("tags")
                val cls =
                    HighwayClass.of(
                        tags?.optString("highway") ?: "",
                        tags?.optString("name") ?: "",
                        tags?.optString("service") ?: "",
                    ) ?: continue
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
