// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.ui

import androidx.compose.foundation.text.selection.LocalTextSelectionColors
import androidx.compose.foundation.text.selection.TextSelectionColors
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily

/** The launcher's colours, as in the design. */
object C {
    val Ground = Color(0xFF0E1116)
    val Pane = Color(0xFF12151B)       // the tablet's side panes
    val Card = Color(0xFF161A21)
    val Dialog = Color(0xFF1B2029)
    val Summary = Color(0xFF12161C)
    val LogBg = Color(0xFF090B0F)
    val LogBorder = Color(0xFF1D222B)
    val Line = Color(0xFF232833)       // card borders, dividers
    val Line2 = Color(0xFF2C323D)
    val Outline = Color(0xFF3A414E)
    val Selected = Color(0xFF1C2431)
    val IconBg = Color(0xFF232A36)
    val Text = Color(0xFFE6E9EF)
    val Muted = Color(0xFF9BA4B4)
    val Sub = Color(0xFFC3CAD6)
    val Icon = Color(0xFFC9D0DC)
    val Dim = Color(0xFF7F8898)        // a disabled button's text
    val Dimmer = Color(0xFF5C6472)
    val Accent = Color(0xFF4DA6FF)     // the logo blue
    val AccentTint = Color(0x244DA6FF)
    val Fill = Color(0xFF1A73D9)       // filled buttons: white text passes 4.5:1
    val Teal = Color(0xFF3DD6C6)
    val Green = Color(0xFF4FCB8D)
    val GreenTint = Color(0x244FCB8D)
    val Orange = Color(0xFFF2A14A)
    val OrangeTint = Color(0x24F2A14A)
    val Red = Color(0xFFFF8A8A)
    val RedTint = Color(0x24FF8A8A)
    val Scrim = Color(0xA8040609)
    val LogText = Color(0xFFB7C0CE)
}

val Mono = FontFamily.Monospace

@Composable
fun LauncherTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = darkColorScheme(
            primary = C.Accent,
            onPrimary = Color.White,
            background = C.Ground,
            onBackground = C.Text,
            surface = C.Card,
            onSurface = C.Text,
            onSurfaceVariant = C.Muted,
            outline = C.Outline,
        ),
    ) {
        CompositionLocalProvider(
            LocalTextSelectionColors provides TextSelectionColors(C.Accent, C.AccentTint),
            content = content,
        )
    }
}
