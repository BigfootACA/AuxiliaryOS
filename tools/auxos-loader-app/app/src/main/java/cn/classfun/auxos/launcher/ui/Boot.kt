// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import cn.classfun.auxos.launcher.BootUi
import cn.classfun.auxos.launcher.UiState
import cn.classfun.auxos.launcher.kexec.BootRunner

class BootActions(val cancel: () -> Unit)

private fun stepTitles(s: UiState) = listOf(
    "检查 Root 与内核版本",
    "载入内核模块",
    "载入镜像",
    "生成设备树",
    "准备跳转",
    "跳转到 AuxOS",
)

@Composable
private fun StepIcon(done: Boolean, active: Boolean, failed: Boolean) {
    Canvas(Modifier.size(26.dp)) {
        val r = size.minDimension / 2
        when {
            failed -> {
                drawCircle(C.Red, r * 10f / 12f)
                val p = Path().apply {
                    moveTo(size.width * 0.36f, size.height * 0.36f); lineTo(size.width * 0.64f, size.height * 0.64f)
                    moveTo(size.width * 0.64f, size.height * 0.36f); lineTo(size.width * 0.36f, size.height * 0.64f)
                }
                drawPath(p, C.Ground, style = Stroke(2.2.dp.toPx(), cap = StrokeCap.Round))
            }
            done -> {
                drawCircle(C.Green, r * 10f / 12f)
                val p = Path().apply {
                    moveTo(size.width * 0.31f, size.height * 0.52f)
                    lineTo(size.width * 0.44f, size.height * 0.65f)
                    lineTo(size.width * 0.69f, size.height * 0.375f)
                }
                drawPath(p, C.Ground, style = Stroke(2.2.dp.toPx(), cap = StrokeCap.Round, join = StrokeJoin.Round))
            }
            active -> {
                drawCircle(C.Accent, r * 9.5f / 12f, style = Stroke(2.dp.toPx()))
                drawCircle(C.Accent, r * 4.5f / 12f)
            }
            else -> drawCircle(C.Outline, r * 9.5f / 12f, style = Stroke(2.dp.toPx()))
        }
    }
}

@Composable
private fun StepRow(title: String, index: Int, b: BootUi, modifier: Modifier = Modifier) {
    val failed = b.error != null && index == b.step
    val done = index < b.step
    val active = index == b.step && !failed
    Row(
        modifier.heightIn(min = 52.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        StepIcon(done, active, failed)
        Text(
            title,
            color = when {
                failed -> C.Red
                index > b.step -> C.Muted
                else -> C.Text
            },
            fontSize = bodySize,
            fontWeight = if (active || failed) FontWeight.Bold else FontWeight.Medium,
        )
    }
}

@Composable
private fun Progress(b: BootUi) {
    val frac = ((b.step + if (b.step == BootRunner.STEPS - 1) 1 else 0).toFloat() / BootRunner.STEPS)
    Box(Modifier.fillMaxWidth().height(6.dp).clip(RoundedCornerShape(3.dp)).background(C.Line)) {
        Box(
            Modifier
                .fillMaxWidth(frac.coerceIn(0f, 1f))
                .height(6.dp)
                .clip(RoundedCornerShape(3.dp))
                .background(if (b.error != null) C.Red else C.Accent),
        )
    }
}

@Composable
private fun LogBox(b: BootUi, modifier: Modifier = Modifier) {
    val state = rememberLazyListState()
    LaunchedEffect(b.logs.size) { if (b.logs.isNotEmpty()) state.animateScrollToItem(b.logs.size - 1) }
    val shape = RoundedCornerShape(14.dp)
    LazyColumn(
        state = state,
        modifier = modifier
            .fillMaxWidth()
            .clip(shape)
            .background(C.LogBg)
            .border(1.dp, C.LogBorder, shape)
            .padding(horizontal = 16.dp, vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(2.dp),
    ) {
        itemsIndexed(b.logs) { _, line ->
            Text(line, color = C.LogText, fontFamily = Mono, fontSize = 12.sp, lineHeight = 19.sp,
                maxLines = 2, overflow = TextOverflow.Ellipsis)
        }
    }
}

@Composable
private fun BootHeader(s: UiState, b: BootUi, large: Boolean) {
    Column(Modifier.heightIn(min = 56.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(
            if (b.error != null) "启动失败" else "正在启动 AuxOS",
            color = C.Text, fontSize = if (large) 24.sp else 21.sp, fontWeight = FontWeight.Bold,
            modifier = Modifier.semantics { heading() },
        )
        val label = when {
            b.error != null -> b.error
            b.step >= BootRunner.STEP_JUMP -> "正在跳转 · ${s.kernelName()}"
            else -> "第 ${b.step + 1} / ${BootRunner.STEPS} 步 · ${s.kernelName()}"
        }
        Text(
            label, color = if (b.error != null) C.Red else C.Muted, fontSize = if (large) 14.sp else 13.sp,
            modifier = Modifier.semantics { liveRegion = LiveRegionMode.Polite },
        )
    }
}

@Composable
private fun ColumnScope.BootButtons(b: BootUi, a: BootActions) {
    when {
        b.error != null -> OutlineButton("返回", a.cancel, Modifier.fillMaxWidth(), height = 56.dp)
        b.step < BootRunner.STEP_ARM -> OutlineButton("取消", a.cancel, Modifier.fillMaxWidth(), height = 56.dp)
        // armed: the jump is all that is left
        else -> OutlineButton("取消", {}, Modifier.fillMaxWidth(), enabled = false, height = 56.dp)
    }
}

@Composable
fun BootPhone(s: UiState, b: BootUi, a: BootActions) {
    Column(
        Modifier.fillMaxSize().padding(start = 20.dp, end = 20.dp, top = 12.dp, bottom = 24.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
    ) {
        BootHeader(s, b, false)
        Progress(b)
        Card(vPadding = 8.dp) {
            stepTitles(s).forEachIndexed { i, t -> StepRow(t, i, b) }
        }
        LogBox(b, Modifier.weight(1f))
        BootButtons(b, a)
    }
}

@Composable
fun BootPortrait(s: UiState, b: BootUi, a: BootActions) {
    Column(
        Modifier.fillMaxSize().padding(start = 40.dp, end = 40.dp, top = 32.dp, bottom = 40.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp),
    ) {
        BootHeader(s, b, true)
        Progress(b)
        Card(vPadding = 8.dp, padding = 20.dp) {
            val titles = stepTitles(s)
            for (row in 0 until 3) {
                Row(horizontalArrangement = Arrangement.spacedBy(20.dp)) {
                    StepRow(titles[row], row, b, Modifier.weight(1f))
                    StepRow(titles[row + 3], row + 3, b, Modifier.weight(1f))
                }
            }
        }
        LogBox(b, Modifier.weight(1f))
        BootButtons(b, a)
    }
}

@Composable
fun BootLand(s: UiState, b: BootUi, a: BootActions) {
    Row(Modifier.fillMaxSize()) {
        Column(
            Modifier
                .width(460.dp)
                .fillMaxHeight()
                .background(C.Pane)
                .padding(start = 32.dp, end = 32.dp, top = 28.dp, bottom = 32.dp),
            verticalArrangement = Arrangement.spacedBy(20.dp),
        ) {
            BootHeader(s, b, true)
            Progress(b)
            Column { stepTitles(s).forEachIndexed { i, t -> StepRow(t, i, b) } }
            Spacer(Modifier.weight(1f))
            BootButtons(b, a)
        }
        Box(Modifier.width(1.dp).fillMaxHeight().background(C.Line))
        Column(
            Modifier.weight(1f).fillMaxHeight().padding(start = 32.dp, end = 32.dp, top = 28.dp, bottom = 32.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Box(Modifier.heightIn(min = 56.dp), contentAlignment = Alignment.BottomStart) {
                Text("日志", color = C.Muted, fontSize = 13.sp)
            }
            LogBox(b, Modifier.weight(1f))
        }
    }
}
