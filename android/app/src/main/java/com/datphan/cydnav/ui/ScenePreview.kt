package com.datphan.cydnav.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.rotate
import androidx.compose.ui.unit.dp
import com.datphan.cydnav.core.ble.Pt
import com.datphan.cydnav.feature.map.Scene

/** Vẽ đúng cảnh cục bộ (dm) app gửi cho CYD, tâm = vị trí hiện tại, nửa cạnh = zoom (m). */
@Composable
fun ScenePreview(
    scene: Scene?,
    route: List<Pt>,
    pos: Pt?,
    heading: Double,
    zoomM: Int,
    modifier: Modifier = Modifier,
) {
    val cs = MaterialTheme.colorScheme
    Box(modifier.fillMaxWidth().aspectRatio(4f / 3f)) {
        Canvas(Modifier.matchParentSize()) {
            drawRect(cs.surfaceVariant)
            val c = pos ?: Pt(0, 0)
            val scale = (size.height / 2f) / (zoomM * 10f) // px / dm

            fun map(p: Pt) = Offset(size.width / 2 + (p.x - c.x) * scale, size.height / 2 - (p.y - c.y) * scale)
            scene?.ways?.forEach { w ->
                val path = Path()
                w.pts.forEachIndexed { i, p -> map(p).let { if (i == 0) path.moveTo(it.x, it.y) else path.lineTo(it.x, it.y) } }
                val width = (7 - w.cls).coerceAtLeast(1) * 1.2f
                drawPath(
                    path,
                    if (w.cls <=
                        2
                    ) {
                        cs.onSurfaceVariant
                    } else {
                        cs.outline
                    },
                    style = Stroke(width.dp.toPx() / 2, cap = StrokeCap.Round),
                )
            }
            if (route.size >= 2) {
                val path = Path()
                route.forEachIndexed { i, p -> map(p).let { if (i == 0) path.moveTo(it.x, it.y) else path.lineTo(it.x, it.y) } }
                drawPath(path, cs.primary, style = Stroke(4.dp.toPx(), cap = StrokeCap.Round))
            }
            if (pos != null) {
                val o = Offset(size.width / 2, size.height / 2)
                rotate(heading.toFloat(), o) {
                    val r = 9.dp.toPx()
                    val tri =
                        Path().apply {
                            moveTo(o.x, o.y - r)
                            lineTo(o.x + r * 0.7f, o.y + r * 0.7f)
                            lineTo(o.x, o.y + r * 0.3f)
                            lineTo(o.x - r * 0.7f, o.y + r * 0.7f)
                            close()
                        }
                    drawPath(tri, cs.error)
                }
            }
        }
    }
}
