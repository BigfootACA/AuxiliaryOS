// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.ui

import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.addPathNodes
import androidx.compose.ui.unit.dp

/** The design's line icons (24 x 24, round strokes), tinted by Icon(). */
object Icons {
    private fun line(name: String, width: Float, vararg paths: String): ImageVector =
        ImageVector.Builder(name, 24.dp, 24.dp, 24f, 24f).apply {
            for (p in paths) addPath(
                pathData = addPathNodes(p),
                stroke = SolidColor(Color.Black),
                strokeLineWidth = width,
                strokeLineCap = StrokeCap.Round,
                strokeLineJoin = StrokeJoin.Round,
            )
        }.build()

    val Settings = line(
        "settings", 1.8f,
        "M4 7H6.6M11.4 7H20M4 17H12.6M17.4 17H20",
        "M11.4 7a2.4 2.4 0 1 1-4.8 0a2.4 2.4 0 1 1 4.8 0z",
        "M17.4 17a2.4 2.4 0 1 1-4.8 0a2.4 2.4 0 1 1 4.8 0z",
    )
    val Lock = line(
        "lock", 1.8f,
        "M7 11h10a2 2 0 0 1 2 2v6a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2v-6a2 2 0 0 1 2-2z",
        "M8 11V8a4 4 0 0 1 8 0v3",
    )
    val Power = line("power", 2.2f, "M12 3V11", "M6.6 6.6a7.6 7.6 0 1 0 10.8 0")
    val Chevron = line("chevron", 2f, "M9 6L15 12L9 18")
    val Back = line("back", 2f, "M15 5L8 12L15 19")
    val Trash = line("trash", 1.8f, "M4 7H20", "M9 7V4H15V7", "M6 7L7 20H17L18 7")
    val Plus = line("plus", 2f, "M12 5V19", "M5 12H19")
    val File = line(
        "file", 1.8f,
        "M14 3H7a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2V8z",
        "M14 3V8H19", "M12 12V18", "M9 15H15",
    )
    val Warning = line("warning", 2f, "M12 4L21 20H3Z", "M12 10V14", "M12 17V17.2")
}
