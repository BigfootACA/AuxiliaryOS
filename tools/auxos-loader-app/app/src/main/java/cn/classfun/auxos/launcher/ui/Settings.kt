// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import cn.classfun.auxos.launcher.BuildConfig
import cn.classfun.auxos.launcher.LauncherViewModel
import cn.classfun.auxos.launcher.Section
import cn.classfun.auxos.launcher.UiState
import cn.classfun.auxos.launcher.data.ImageKind
import cn.classfun.auxos.launcher.data.StoredImage

class SettingsActions(
    val back: () -> Unit,
    val pickSection: (Section) -> Unit,
    val toggleFullMem: () -> Unit,
    val toggleKeepDisplay: () -> Unit,
    val toggleAdbKeys: () -> Unit,
    val openCmdline: () -> Unit,
    val import: (ImageKind) -> Unit,
    val delete: (StoredImage) -> Unit,
    val openLog: () -> Unit,
    val exportLog: () -> Unit,
)

class CmdlineActions(
    val edit: (String) -> Unit,
    val reset: () -> Unit,
    val save: () -> Unit,
    val back: () -> Unit,
)

private fun kindLabel(kind: ImageKind) = when (kind) {
    ImageKind.Kernel -> "内核"
    ImageKind.Initramfs -> "initramfs"
}

@Composable
private fun OptionsSection(s: UiState, a: SettingsActions, withCmdline: Boolean) {
    Card(Modifier.widthIn(max = 640.dp)) {
        if (withCmdline) CardLabel("默认启动选项")
        ToggleRow("全内存模式", s.fullMem, a.toggleFullMem)
        Divider()
        ToggleRow("保持显示", s.keepDisplay, a.toggleKeepDisplay)
        Divider()
        ToggleRow(
            "带入 adb 授权", s.adbKeys, a.toggleAdbKeys,
            "把 Android 已授权的 adb 主机（/data/misc/adb/adb_keys）带进 AuxOS，这些主机可直接以 adb 连入",
        )
        if (withCmdline) {
            Divider()
            ChevronRow("内核命令行", a.openCmdline)
        }
    }
}

@Composable
private fun ImagesSection(s: UiState, a: SettingsActions, withLabel: Boolean) {
    Card(Modifier.widthIn(max = 640.dp)) {
        if (withLabel) CardLabel("镜像")
        Row(
            Modifier.fillMaxWidth().heightIn(min = 52.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Text("内核", color = C.Muted, fontSize = 13.sp, modifier = Modifier.width(76.dp))
            Text("内置 AuxOS", color = C.Text, fontSize = bodySize, modifier = Modifier.weight(1f))
            Pill("默认", C.Accent, C.AccentTint)
        }
        for (img in s.kernels + s.initramfses) {
            Divider()
            Row(
                Modifier.fillMaxWidth().heightIn(min = 52.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Text(kindLabel(img.kind), color = C.Muted, fontSize = 13.sp, modifier = Modifier.width(76.dp))
                Text(img.name, color = C.Text, fontSize = 15.sp, fontFamily = Mono, modifier = Modifier.weight(1f))
                Box(Modifier.padding(start = 0.dp)) {
                    IconAction(Icons.Trash, "删除 ${img.name}", { a.delete(img) }, tint = C.Muted)
                }
            }
        }
        Divider()
        Row(
            Modifier.fillMaxWidth().heightIn(min = 52.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Icon(Icons.Plus, null, tint = C.Accent, modifier = Modifier.size(18.dp))
            Spacer(Modifier.width(8.dp))
            Text("导入", color = C.Accent, fontSize = bodySize, fontWeight = FontWeight.Medium, modifier = Modifier.weight(1f))
            TextAction("内核", { a.import(ImageKind.Kernel) })
            Spacer(Modifier.width(4.dp))
            TextAction("initramfs", { a.import(ImageKind.Initramfs) })
        }
    }
}

@Composable
private fun LogsSection(s: UiState, a: SettingsActions, withLabel: Boolean) {
    Card(Modifier.widthIn(max = 640.dp)) {
        if (withLabel) CardLabel("日志")
        ChevronRow("上次启动日志", a.openLog, trailing = s.lastLogTime ?: "无")
        Divider()
        ChevronRow("导出日志", a.exportLog)
    }
}

@Composable
private fun AboutSection(s: UiState, withLabel: Boolean) {
    Card(Modifier.widthIn(max = 640.dp), vPadding = 6.dp) {
        if (withLabel) CardLabel("关于")
        InfoRow("App 版本", BuildConfig.VERSION_NAME)
        InfoRow("内置 AuxOS", s.builtinVersion ?: "无")
        InfoRow("内核模块", s.device.kmi ?: "非 GKI 内核")
        InfoRow("内核版本", s.device.shortRelease)
        InfoRow("设备", s.device.model, mono = false) {
            if (s.supported) Pill("支持", C.Green, C.GreenTint) else Pill("不支持", C.Orange, C.OrangeTint)
        }
    }
}

@Composable
fun SettingsPhone(s: UiState, a: SettingsActions) {
    Column(
        Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(start = 20.dp, end = 20.dp, top = 12.dp, bottom = 24.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        BackHeader("设置", a.back)
        OptionsSection(s, a, withCmdline = true)
        ImagesSection(s, a, withLabel = true)
        LogsSection(s, a, withLabel = true)
        AboutSection(s, withLabel = true)
    }
}

private val sections = listOf(
    Section.Options to "默认启动选项",
    Section.Cmdline to "内核命令行",
    Section.Images to "镜像",
    Section.Logs to "日志",
    Section.About to "关于",
)

/** The tablet settings: sections on the left, the chosen one on the right. */
@Composable
fun SettingsTablet(s: UiState, a: SettingsActions, c: CmdlineActions, navWidth: Dp, textHeight: Dp) {
    Row(Modifier.fillMaxSize()) {
        Column(
            Modifier
                .width(navWidth)
                .fillMaxHeight()
                .background(C.Pane)
                .padding(horizontal = 16.dp, vertical = 20.dp),
            verticalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            Box(Modifier.padding(start = 6.dp, bottom = 8.dp)) { BackHeader("设置", a.back) }
            for ((sec, label) in sections) {
                val cur = s.section == sec
                Box(
                    Modifier
                        .fillMaxWidth()
                        .height(48.dp)
                        .clip(RoundedCornerShape(12.dp))
                        .background(if (cur) C.Selected else C.Pane)
                        .clickable(role = Role.Tab) { a.pickSection(sec) }
                        .semantics { selected = cur }
                        .padding(horizontal = 14.dp),
                    contentAlignment = Alignment.CenterStart,
                ) {
                    Text(
                        label, color = if (cur) C.Accent else C.Text, fontSize = 15.sp,
                        fontWeight = if (cur) FontWeight.Bold else FontWeight.Normal,
                    )
                }
            }
        }
        Box(Modifier.width(1.dp).fillMaxHeight().background(C.Line))
        Column(
            Modifier
                .weight(1f)
                .fillMaxHeight()
                .padding(start = 32.dp, end = 32.dp, top = 20.dp, bottom = 32.dp),
            verticalArrangement = Arrangement.spacedBy(16.dp),
        ) {
            Box(Modifier.heightIn(min = 56.dp), contentAlignment = Alignment.CenterStart) {
                Text(
                    sections.first { it.first == s.section }.second,
                    color = C.Text, fontSize = 20.sp, fontWeight = FontWeight.Bold,
                    modifier = Modifier.semantics { heading() },
                )
            }
            when (s.section) {
                Section.Cmdline -> CmdlineEditor(s, c, textHeight, Modifier.weight(1f), buttonsAtEnd = true)
                else -> Column(
                    Modifier.weight(1f).verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(16.dp),
                ) {
                    when (s.section) {
                        Section.Options -> OptionsSection(s, a, withCmdline = false)
                        Section.Images -> ImagesSection(s, a, withLabel = false)
                        Section.Logs -> LogsSection(s, a, withLabel = false)
                        Section.About -> AboutSection(s, withLabel = false)
                        Section.Cmdline -> Unit
                    }
                }
            }
        }
    }
}

val CMDLINE_PRESETS = listOf(
    "loglevel=7", "panic=0", "bootlogo=0", "qcom_ufs.readonly=1", "usb_gadget_functions=adb", "keep_bootcon",
)

/** Adds or removes [p]; adding replaces another value of the same key. */
fun toggleParam(cmdline: String, p: String): String {
    val tokens = cmdline.trim().split(Regex("\\s+")).filter { it.isNotEmpty() }
    val key = p.substringBefore('=')
    return if (p in tokens) {
        tokens.filter { it != p }
    } else {
        tokens.filter { it.substringBefore('=') != key } + p
    }.joinToString(" ")
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun CmdlineEditor(s: UiState, c: CmdlineActions, textHeight: Dp, modifier: Modifier = Modifier, buttonsAtEnd: Boolean) {
    val error = LauncherViewModel.cmdlineError(s.cmdline)
    val tokens = s.cmdline.trim().split(Regex("\\s+")).toSet()
    Column(modifier, verticalArrangement = Arrangement.spacedBy(14.dp)) {
        Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text("命令行", color = C.Muted, fontSize = 13.sp)
            val shape = RoundedCornerShape(14.dp)
            BasicTextField(
                value = s.cmdline,
                onValueChange = c.edit,
                textStyle = TextStyle(color = C.Text, fontFamily = Mono, fontSize = 13.sp, lineHeight = 21.sp),
                cursorBrush = SolidColor(C.Accent),
                keyboardOptions = KeyboardOptions(
                    capitalization = KeyboardCapitalization.None,
                    autoCorrectEnabled = false,
                    keyboardType = KeyboardType.Ascii,
                ),
                modifier = Modifier
                    .fillMaxWidth()
                    .height(textHeight)
                    .clip(shape)
                    .background(C.LogBg)
                    .border(1.dp, if (error != null) C.Red else C.Line2, shape)
                    .padding(horizontal = 14.dp, vertical = 12.dp)
                    .semantics { contentDescription = "命令行" },
            )
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Text(error ?: "", color = C.Red, fontSize = 12.sp, modifier = Modifier.weight(1f))
                Text(
                    "${s.cmdline.length} / ${LauncherViewModel.CMDLINE_MAX}",
                    color = C.Muted, fontSize = 12.sp, fontFamily = Mono,
                )
            }
        }
        Card(vPadding = 12.dp) {
            Text("常用参数", color = C.Muted, fontSize = 13.sp, modifier = Modifier.padding(bottom = 10.dp))
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp),
                modifier = Modifier.padding(bottom = 4.dp),
            ) {
                for (p in CMDLINE_PRESETS) {
                    val on = p in tokens
                    val shape = RoundedCornerShape(20.dp)
                    Box(
                        Modifier
                            .height(40.dp)
                            .clip(shape)
                            .background(if (on) C.AccentTint else C.Card)
                            .border(1.dp, if (on) C.Accent else C.Outline, shape)
                            .clickable(role = Role.Checkbox) { c.edit(toggleParam(s.cmdline, p)) }
                            .semantics { selected = on }
                            .padding(horizontal = 14.dp),
                        contentAlignment = Alignment.Center,
                    ) {
                        Text(p, color = if (on) C.Accent else C.Sub, fontFamily = Mono, fontSize = 12.5.sp)
                    }
                }
            }
        }
        Spacer(Modifier.weight(1f))
        Row(
            Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(12.dp, if (buttonsAtEnd) Alignment.End else Alignment.Start),
        ) {
            val m = if (buttonsAtEnd) Modifier.width(160.dp) else Modifier.weight(1f)
            OutlineButton("恢复默认", c.reset, m)
            FilledButton("保存", c.save, m, enabled = error == null)
        }
    }
}

@Composable
fun CmdlinePhone(s: UiState, c: CmdlineActions) {
    Column(Modifier.fillMaxSize().padding(start = 20.dp, end = 20.dp, top = 12.dp, bottom = 24.dp)) {
        BackHeader("内核命令行", c.back)
        Spacer(Modifier.height(14.dp))
        CmdlineEditor(s, c, 168.dp, Modifier.weight(1f), buttonsAtEnd = false)
    }
}

@Composable
fun LogPage(text: String, onBack: () -> Unit) {
    Column(Modifier.fillMaxSize().padding(start = 20.dp, end = 20.dp, top = 12.dp, bottom = 24.dp)) {
        BackHeader("上次启动日志", onBack)
        Spacer(Modifier.height(12.dp))
        val shape = RoundedCornerShape(12.dp)
        Text(
            text.ifEmpty { "还没有启动过" },
            color = C.LogText, fontFamily = Mono, fontSize = 12.sp, lineHeight = 19.sp,
            modifier = Modifier
                .fillMaxWidth()
                .weight(1f)
                .clip(shape)
                .background(C.LogBg)
                .border(1.dp, C.LogBorder, shape)
                .verticalScroll(rememberScrollState())
                .padding(14.dp),
        )
    }
}
