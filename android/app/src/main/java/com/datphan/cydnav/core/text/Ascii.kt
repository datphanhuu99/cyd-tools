package com.datphan.cydnav.core.text

import java.text.Normalizer

/** Bỏ dấu tiếng Việt → ASCII cho màn CYD (font không có glyph tiếng Việt). */
object Ascii {
    private val marks = Regex("\\p{M}+")

    fun strip(s: String): String {
        val pre = s.replace('đ', 'd').replace('Đ', 'D')
        val noMarks = marks.replace(Normalizer.normalize(pre, Normalizer.Form.NFD), "")
        return noMarks.filter { it.code in 0x20..0x7E }
    }
}
