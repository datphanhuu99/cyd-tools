package com.datphan.cydnav.core.net

import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder

/** HTTP tối giản bằng HttpURLConnection (không thêm thư viện). Gọi từ Dispatchers.IO. */
object Http {
    const val USER_AGENT = "CYD-Nav/0.1 (github.com/datphanhuu99/cyd-tools)"

    fun enc(s: String): String = URLEncoder.encode(s, "UTF-8")

    fun get(url: String): String = request(url, null)

    fun postForm(
        url: String,
        body: String,
    ): String = request(url, body)

    private fun request(
        url: String,
        body: String?,
    ): String {
        val c = URL(url).openConnection() as HttpURLConnection
        try {
            c.connectTimeout = 15_000
            c.readTimeout = 60_000
            c.setRequestProperty("User-Agent", USER_AGENT)
            c.setRequestProperty("Accept-Language", "vi,en")
            if (body != null) {
                c.requestMethod = "POST"
                c.doOutput = true
                c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded")
                c.outputStream.use { it.write(body.toByteArray()) }
            }
            val code = c.responseCode
            if (code !in 200..299) throw IOException("HTTP $code")
            return c.inputStream.bufferedReader().use { it.readText() }
        } finally {
            c.disconnect()
        }
    }
}
