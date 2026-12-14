// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.paneTitle
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import cn.classfun.auxos.launcher.UiState

/** A dimmed backdrop that closes on a tap outside its content. */
@Composable
private fun Scrim(onDismiss: () -> Unit, align: Alignment, content: @Composable () -> Unit) {
    Box(
        Modifier
            .fillMaxSize()
            .background(C.Scrim)
            .clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
                onClickLabel = "关闭",
                onClick = onDismiss,
            ),
        contentAlignment = align,
    ) {
        // swallow taps on the content itself
        Box(Modifier.clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) {}) {
            content()
        }
    }
}

@Composable
private fun Radio(selected: Boolean) {
    Box(
        Modifier
            .size(22.dp)
            .clip(CircleShape)
            .border(2.dp, if (selected) C.Accent else Color(0xFF4A5260), CircleShape),
        contentAlignment = Alignment.Center,
    ) {
        if (selected) Box(Modifier.size(10.dp).clip(CircleShape).background(C.Accent))
    }
}

@Composable
private fun Option(selected: Boolean, title: String, onClick: () -> Unit, mono: Boolean = false, tag: (@Composable () -> Unit)? = null) {
    val shape = RoundedCornerShape(14.dp)
    Row(
        Modifier
            .fillMaxWidth()
            .clip(shape)
            .background(if (selected) C.Selected else Color.Transparent)
            .border(1.dp, if (selected) C.Accent else C.Line2, shape)
            .clickable(role = Role.RadioButton, onClick = onClick)
            .padding(14.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Radio(selected)
        Text(
            title, color = C.Text, fontSize = bodySize, fontWeight = FontWeight.Medium,
            fontFamily = if (mono) Mono else null, maxLines = 1, overflow = TextOverflow.Ellipsis,
            modifier = Modifier.weight(1f),
        )
        tag?.invoke()
    }
}

@Composable
private fun ColumnScope.KernelOptions(s: UiState, select: (String?) -> Unit, importKernel: () -> Unit, done: () -> Unit) {
    Text(
        "选择内核", color = C.Text, fontSize = 18.sp, fontWeight = FontWeight.Bold,
        modifier = Modifier.padding(top = 8.dp, bottom = 4.dp).semantics { heading() },
    )
    Column(
        Modifier.weight(1f, fill = false).verticalScroll(rememberScrollState()),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Option(s.kernel == null, "内置 AuxOS", { select(null) }) { Pill("推荐", C.Green, C.GreenTint) }
        for (k in s.kernels) Option(s.kernel == k.name, k.name, { select(k.name) }, mono = true)
        val shape = RoundedCornerShape(14.dp)
        Row(
            Modifier
                .fillMaxWidth()
                .clip(shape)
                .border(1.dp, C.Outline, shape)
                .clickable(role = Role.Button, onClick = importKernel)
                .padding(14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Icon(Icons.File, null, tint = C.Icon, modifier = Modifier.size(22.dp))
            Text("从文件选择…", color = C.Text, fontSize = bodySize, fontWeight = FontWeight.Medium)
        }
    }
    FilledButton("完成", done, Modifier.fillMaxWidth().padding(top = 6.dp))
}

/** Phone: a bottom sheet. Tablet: a centred dialog. */
@Composable
fun KernelPicker(s: UiState, sheet: Boolean, select: (String?) -> Unit, importKernel: () -> Unit, close: () -> Unit) {
    if (sheet) {
        Scrim(close, Alignment.BottomCenter) {
            Column(
                Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(topStart = 22.dp, topEnd = 22.dp))
                    .background(C.Card)
                    .semantics { paneTitle = "选择内核" }
                    .padding(start = 20.dp, end = 20.dp, top = 10.dp, bottom = 24.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Box(
                    Modifier.align(Alignment.CenterHorizontally).width(36.dp).height(4.dp)
                        .clip(CircleShape).background(C.Outline),
                )
                KernelOptions(s, select, importKernel, close)
            }
        }
    } else {
        Scrim(close, Alignment.Center) {
            Column(
                Modifier
                    .width(480.dp)
                    .clip(RoundedCornerShape(22.dp))
                    .background(C.Dialog)
                    .border(1.dp, C.Line2, RoundedCornerShape(22.dp))
                    .semantics { paneTitle = "选择内核" }
                    .padding(24.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                KernelOptions(s, select, importKernel, close)
            }
        }
    }
}

@Composable
private fun SummaryRow(label: String, value: String) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
        Text(label, color = C.Muted, fontSize = 14.sp)
        Text(value, color = C.Text, fontSize = 14.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

@Composable
fun ConfirmDialog(s: UiState, sheetWidth: Boolean, onCancel: () -> Unit, onBoot: () -> Unit) {
    Scrim(onCancel, Alignment.Center) {
        val shape = RoundedCornerShape(22.dp)
        Column(
            Modifier
                .then(if (sheetWidth) Modifier.fillMaxWidth().padding(horizontal = 24.dp) else Modifier.width(440.dp))
                .widthIn(max = 480.dp)
                .clip(shape)
                .background(C.Dialog)
                .border(1.dp, C.Line2, shape)
                .semantics { paneTitle = "确认启动" }
                .padding(22.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            Box(
                Modifier.size(48.dp).clip(CircleShape).background(C.IconBg),
                contentAlignment = Alignment.Center,
            ) { Icon(Icons.Power, null, tint = C.Accent, modifier = Modifier.size(24.dp)) }
            Text(
                "启动 AuxOS？", color = C.Text, fontSize = 19.sp, fontWeight = FontWeight.Bold,
                modifier = Modifier.semantics { heading() },
            )
            val warnShape = RoundedCornerShape(12.dp)
            Row(
                Modifier
                    .fillMaxWidth()
                    .clip(warnShape)
                    .background(Color(0x1FF2A14A))
                    .border(1.dp, Color(0x59F2A14A), warnShape)
                    .semantics(mergeDescendants = true) { liveRegion = LiveRegionMode.Assertive }
                    .padding(horizontal = 14.dp, vertical = 12.dp),
                horizontalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Icon(Icons.Warning, null, tint = C.Orange, modifier = Modifier.size(18.dp).padding(top = 1.dp))
                Text("Android 会立即停止，未保存的数据将丢失", color = C.Orange, fontSize = 13.sp, lineHeight = 20.sp)
            }
            Column(
                Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(C.Summary)
                    .padding(horizontal = 14.dp, vertical = 10.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                SummaryRow("内核", s.kernelName())
                SummaryRow("initramfs", s.initramfs ?: "未添加")
                SummaryRow("全内存模式", if (s.fullMem) "开" else "关")
                SummaryRow("带入 adb 授权", if (s.adbKeys) "开" else "关")
                SummaryRow("保持显示", if (s.keepDisplay) "开" else "关")
            }
            Row(Modifier.padding(top = 4.dp), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                OutlineButton("取消", onCancel, Modifier.weight(1f), height = 48.dp, radius = 14.dp)
                FilledButton("启动", onBoot, Modifier.weight(1f), height = 48.dp, radius = 14.dp, fontSize = 15.sp)
            }
        }
    }
}

/** A short notice at the bottom; a tap dismisses it. */
@Composable
fun Notice(text: String, onDismiss: () -> Unit) {
    Box(Modifier.fillMaxSize().padding(24.dp), contentAlignment = Alignment.BottomCenter) {
        Text(
            text, color = C.Text, fontSize = 14.sp,
            modifier = Modifier
                .widthIn(max = 520.dp)
                .clip(RoundedCornerShape(12.dp))
                .background(C.Dialog)
                .border(1.dp, C.Line2, RoundedCornerShape(12.dp))
                .clickable(onClickLabel = "关闭", onClick = onDismiss)
                .semantics { liveRegion = LiveRegionMode.Polite; contentDescription = text }
                .padding(horizontal = 16.dp, vertical = 12.dp),
        )
    }
}
