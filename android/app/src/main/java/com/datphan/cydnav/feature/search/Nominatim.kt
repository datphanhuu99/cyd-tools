package com.datphan.cydnav.feature.search

import com.datphan.cydnav.core.geo.LatLon
import com.datphan.cydnav.core.net.Http
import org.json.JSONArray

data class Place(
    val name: String,
    val pos: LatLon,
)

/** Nominatim: tối đa 1 yêu cầu/giây (chính sách OSMF), có cache theo truy vấn. */
class Nominatim(
    private val baseUrl: () -> String = { "https://nominatim.openstreetmap.org" },
) {
    private val cache = LinkedHashMap<String, List<Place>>()
    private var lastAt = 0L

    suspend fun search(q: String): List<Place> {
        val key = q.trim().lowercase()
        cache[key]?.let { return it }
        val wait = 1100 - (System.currentTimeMillis() - lastAt)
        if (wait > 0) kotlinx.coroutines.delay(wait)
        lastAt = System.currentTimeMillis()
        val body = Http.get("${baseUrl()}/search?format=jsonv2&limit=8&q=${Http.enc(q.trim())}")
        return parse(body).also {
            cache[key] = it
            if (cache.size > 50) cache.remove(cache.keys.first())
        }
    }

    companion object {
        fun parse(json: String): List<Place> {
            val a = JSONArray(json)
            return (0 until a.length()).map {
                val o = a.getJSONObject(it)
                Place(o.optString("display_name"), LatLon(o.getString("lat").toDouble(), o.getString("lon").toDouble()))
            }
        }

        /** "lat, lon" → toạ độ, null nếu không hợp lệ. */
        fun parseCoords(s: String): LatLon? {
            val parts = s.split(',', ';', ' ').map { it.trim() }.filter { it.isNotEmpty() }
            if (parts.size != 2) return null
            val lat = parts[0].toDoubleOrNull() ?: return null
            val lon = parts[1].toDoubleOrNull() ?: return null
            if (lat !in -90.0..90.0 || lon !in -180.0..180.0) return null
            return LatLon(lat, lon)
        }
    }
}
