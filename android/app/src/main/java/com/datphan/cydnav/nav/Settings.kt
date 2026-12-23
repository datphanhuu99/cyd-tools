package com.datphan.cydnav.nav

import android.content.Context
import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.feature.search.Place
import org.json.JSONArray
import org.json.JSONObject

/** Cài đặt + điểm đến gần đây (SharedPreferences, không cần DataStore). */
class Settings(
    ctx: Context,
) {
    private val p = ctx.getSharedPreferences("cyd_nav", Context.MODE_PRIVATE)

    var osrmUrl: String
        get() = p.getString("osrm", DEFAULT_OSRM) ?: DEFAULT_OSRM
        set(v) = p.edit().putString("osrm", v.trim().ifEmpty { DEFAULT_OSRM }).apply()

    var profile: String
        get() = p.getString("profile", "driving") ?: "driving"
        set(v) = p.edit().putString("profile", v).apply()

    /** 0 = theo hệ thống, 1 = sáng, 2 = tối. */
    var theme: Int
        get() = p.getInt("theme", 0)
        set(v) = p.edit().putInt("theme", v).apply()

    var recent: List<Place>
        get() =
            runCatching {
                val a = JSONArray(p.getString("recent", "[]"))
                (0 until a.length()).map {
                    val o = a.getJSONObject(it)
                    Place(o.getString("n"), LatLon(o.getDouble("a"), o.getDouble("o")))
                }
            }.getOrDefault(emptyList())
        set(v) {
            val a = JSONArray()
            v.take(8).forEach { a.put(JSONObject().put("n", it.name).put("a", it.pos.lat).put("o", it.pos.lon)) }
            p.edit().putString("recent", a.toString()).apply()
        }

    fun addRecent(pl: Place) {
        recent = listOf(pl) + recent.filter { it.pos != pl.pos }
    }

    companion object {
        const val DEFAULT_OSRM = "https://router.project-osrm.org"
    }
}
