package com.datphan.cydnav.ui

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp

// Seed #3E7F8C (xanh mòng két nhạt — dẫn đường). Nền/chữ theo base trong standards/tokens.json.
private val Light =
    lightColorScheme(
        primary = Color(0xFF156874),
        onPrimary = Color(0xFFFFFFFF),
        primaryContainer = Color(0xFFA2EEFC),
        onPrimaryContainer = Color(0xFF001F24),
        secondary = Color(0xFF4A6267),
        secondaryContainer = Color(0xFFCDE7EC),
        background = Color(0xFFF7F8FA),
        surface = Color(0xFFFFFFFF),
        surfaceVariant = Color(0xFFEEF1F5),
        outline = Color(0xFFD5DAE1),
        onSurface = Color(0xFF1F2933),
        onBackground = Color(0xFF1F2933),
        onSurfaceVariant = Color(0xFF5F6B7A),
        error = Color(0xFFB3261E),
        onError = Color(0xFFFFFFFF),
    )

private val Dark =
    darkColorScheme(
        primary = Color(0xFF85D2E0),
        onPrimary = Color(0xFF00363D),
        primaryContainer = Color(0xFF004F58),
        onPrimaryContainer = Color(0xFFA2EEFC),
        secondary = Color(0xFFB1CBD0),
        secondaryContainer = Color(0xFF334B4F),
        background = Color(0xFF16191D),
        surface = Color(0xFF1E2227),
        surfaceVariant = Color(0xFF2A2F36),
        outline = Color(0xFF3A414A),
        onSurface = Color(0xFFE4E7EB),
        onBackground = Color(0xFFE4E7EB),
        onSurfaceVariant = Color(0xFFA3ACB8),
        error = Color(0xFFF2B8B5),
        onError = Color(0xFF601410),
    )

private val AppShapes =
    Shapes(small = RoundedCornerShape(8.dp), medium = RoundedCornerShape(12.dp), large = RoundedCornerShape(28.dp))

/** theme: 0 hệ thống, 1 sáng, 2 tối. */
@Composable
fun CydNavTheme(
    theme: Int,
    content: @Composable () -> Unit,
) {
    val dark =
        when (theme) {
            1 -> false
            2 -> true
            else -> isSystemInDarkTheme()
        }
    MaterialTheme(colorScheme = if (dark) Dark else Light, shapes = AppShapes, content = content)
}
