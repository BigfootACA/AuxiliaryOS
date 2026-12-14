// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.ui

import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import cn.classfun.auxos.launcher.R
import cn.classfun.auxos.launcher.RootState

/** True on the tablet layouts: slightly larger type and corners. */
val LocalLarge = compositionLocalOf { false }

private val large @Composable get() = LocalLarge.current
val bodySize: TextUnit @Composable get() = if (large) 16.sp else 15.sp
private val cardRadius: Dp @Composable get() = if (large) 18.dp else 16.dp

@Composable
fun Logo(markSize: Dp = 34.dp, wordHeight: Dp = 28.dp) {
    Row(
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
        modifier = Modifier.semantics(mergeDescendants = true) {
            contentDescription = "AuxiliaryOS"
            heading()
        },
    ) {
        Image(painterResource(R.drawable.auxos_logo), null, Modifier.size(markSize))
        Image(
            painterResource(R.drawable.auxos_wordmark), null,
            Modifier.height(wordHeight).width(wordHeight * (370.71f / 96f)),
        )
    }
}

@Composable
fun Card(
    modifier: Modifier = Modifier,
    padding: Dp = 16.dp,
    vPadding: Dp = 4.dp,
    content: @Composable ColumnScope.() -> Unit,
) {
    val shape = RoundedCornerShape(cardRadius)
    Column(
        modifier
            .clip(shape)
            .background(C.Card)
            .border(1.dp, C.Line, shape)
            .padding(horizontal = padding, vertical = vPadding),
        content = content,
    )
}

@Composable
fun CardLabel(text: String) {
    Text(text, color = C.Muted, fontSize = 13.sp, modifier = Modifier.padding(top = 8.dp, bottom = 2.dp))
}

@Composable
fun Divider() {
    Box(Modifier.fillMaxWidth().height(1.dp).background(C.Line))
}

@Composable
fun Pill(text: String, fg: Color, bg: Color) {
    Text(
        text, color = fg, fontSize = 12.sp, fontWeight = FontWeight.Medium,
        modifier = Modifier.clip(CircleShape).background(bg).padding(horizontal = 10.dp, vertical = 3.dp),
    )
}

@Composable
fun Switch(on: Boolean) {
    Box(
        Modifier
            .size(46.dp, 28.dp)
            .clip(CircleShape)
            .background(if (on) C.Accent else C.Line2)
            .padding(3.dp),
        contentAlignment = if (on) Alignment.CenterEnd else Alignment.CenterStart,
    ) {
        Box(Modifier.size(22.dp).clip(CircleShape).background(if (on) Color.White else C.Muted))
    }
}

@Composable
fun ToggleRow(title: String, on: Boolean, onToggle: () -> Unit, sub: String? = null) {
    Row(
        Modifier
            .fillMaxWidth()
            .heightIn(min = if (sub != null) 60.dp else 52.dp)
            .toggleable(value = on, role = Role.Switch, onValueChange = { onToggle() })
            .padding(vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(title, color = C.Text, fontSize = bodySize)
            if (sub != null) Text(sub, color = C.Muted, fontSize = 12.sp)
        }
        Switch(on)
    }
}

@Composable
fun ChevronRow(title: String, onClick: () -> Unit, trailing: String? = null) {
    Row(
        Modifier
            .fillMaxWidth()
            .heightIn(min = 52.dp)
            .clickable(role = Role.Button, onClick = onClick),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Text(title, color = C.Text, fontSize = bodySize, modifier = Modifier.weight(1f))
        if (trailing != null) Text(trailing, color = C.Muted, fontSize = 13.sp, fontFamily = Mono)
        Icon(Icons.Chevron, null, tint = C.Muted, modifier = Modifier.size(18.dp))
    }
}

@Composable
fun InfoRow(label: String, value: String, mono: Boolean = true, extra: (@Composable RowScope.() -> Unit)? = null) {
    Row(
        Modifier.fillMaxWidth().heightIn(min = 44.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Text(label, color = C.Text, fontSize = bodySize, modifier = Modifier.weight(1f))
        Text(value, color = C.Sub, fontSize = 13.sp, fontFamily = if (mono) Mono else null)
        extra?.invoke(this)
    }
}

/** A text action at a row's end: at least 44 dp tall, flush with the card edge. */
@Composable
fun TextAction(text: String, onClick: () -> Unit, color: Color = C.Accent) {
    Box(
        Modifier
            .offset(x = 12.dp)
            .heightIn(min = 44.dp)
            .clip(RoundedCornerShape(10.dp))
            .clickable(role = Role.Button, onClick = onClick)
            .padding(horizontal = 12.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, color = color, fontSize = 14.sp, fontWeight = FontWeight.Medium)
    }
}

@Composable
fun IconAction(icon: ImageVector, label: String, onClick: () -> Unit, tint: Color = C.Icon, size: Dp = 44.dp) {
    Box(
        Modifier
            .size(size)
            .clip(CircleShape)
            .clickable(role = Role.Button, onClick = onClick)
            .semantics { contentDescription = label },
        contentAlignment = Alignment.Center,
    ) {
        Icon(icon, null, tint = tint, modifier = Modifier.size(22.dp))
    }
}

@Composable
fun FilledButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    icon: ImageVector? = null,
    height: Dp = 52.dp,
    fontSize: TextUnit = 16.sp,
    radius: Dp = 16.dp,
) {
    val shape = RoundedCornerShape(radius)
    Row(
        modifier
            .height(height)
            .clip(shape)
            .background(if (enabled) C.Fill else C.Line)
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick),
        horizontalArrangement = Arrangement.Center,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        val fg = if (enabled) Color.White else C.Dim
        if (icon != null) {
            Icon(icon, null, tint = fg, modifier = Modifier.size(if (height > 64.dp) 24.dp else 22.dp))
            Spacer(Modifier.width(10.dp))
        }
        Text(text, color = fg, fontSize = fontSize, fontWeight = FontWeight.Bold)
    }
}

@Composable
fun OutlineButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    color: Color = C.Text,
    border: Color = C.Outline,
    height: Dp = 52.dp,
    radius: Dp = 16.dp,
) {
    val shape = RoundedCornerShape(radius)
    Box(
        modifier
            .height(height)
            .clip(shape)
            .border(1.dp, if (enabled) border else C.Line, shape)
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, color = if (enabled) color else C.Dimmer, fontSize = 16.sp, fontWeight = FontWeight.Medium)
    }
}

@Composable
fun BackHeader(title: String, onBack: () -> Unit) {
    Row(
        Modifier.heightIn(min = 56.dp).offset(x = (-12).dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        IconAction(Icons.Back, "返回", onBack, tint = C.Text)
        Text(
            title, color = C.Text, fontSize = 20.sp, fontWeight = FontWeight.Bold,
            modifier = Modifier.semantics { heading() },
        )
    }
}

@Composable
fun RootCard(root: RootState, onAsk: () -> Unit) {
    val (label, fg, bg) = when (root) {
        RootState.None -> Triple("未授权", C.Orange, C.OrangeTint)
        RootState.Asking -> Triple("授权中", C.Orange, C.OrangeTint)
        RootState.Granted -> Triple("已授权", C.Green, C.GreenTint)
        RootState.Denied -> Triple("被拒绝", C.Red, C.RedTint)
    }
    Card(padding = if (large) 18.dp else 16.dp, vPadding = if (large) 18.dp else 16.dp) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Icon(Icons.Lock, null, tint = C.Icon, modifier = Modifier.size(20.dp))
            Text(
                "Root 权限", color = C.Text, fontSize = if (large) 16.sp else 15.sp,
                fontWeight = FontWeight.Medium, modifier = Modifier.weight(1f),
            )
            Pill(label, fg, bg)
        }
        val h = if (large) 48.dp else 44.dp
        when (root) {
            RootState.None -> {
                Spacer(Modifier.height(10.dp))
                OutlineButton("申请 Root", onAsk, Modifier.fillMaxWidth(), color = C.Accent, border = C.Accent, height = h, radius = 12.dp)
            }
            RootState.Asking -> {
                Spacer(Modifier.height(10.dp))
                OutlineButton("等待授权…", {}, Modifier.fillMaxWidth(), enabled = false, height = h, radius = 12.dp)
            }
            RootState.Denied -> {
                Spacer(Modifier.height(10.dp))
                OutlineButton("重试", onAsk, Modifier.fillMaxWidth(), color = C.Accent, border = C.Accent, height = h, radius = 12.dp)
            }
            RootState.Granted -> Unit
        }
    }
}
