package cn.classfun.auxos.launcher.ui

import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import cn.classfun.auxos.launcher.R
import cn.classfun.auxos.launcher.UiState

/** What the home screens call back into. */
class HomeActions(
    val askRoot: () -> Unit,
    val openSettings: () -> Unit,
    val openKernelPicker: () -> Unit,
    val addInitramfs: () -> Unit,
    val removeInitramfs: () -> Unit,
    val addDtb: () -> Unit,
    val removeDtb: () -> Unit,
    val toggleFullMem: () -> Unit,
    val toggleKeepDisplay: () -> Unit,
    val openCmdline: () -> Unit,
    val boot: () -> Unit,
)

fun UiState.kernelName(): String = kernel ?: "内置 AuxOS"

@Composable
private fun ImageRow(label: String, value: String, set: Boolean, action: String, onAction: () -> Unit, strong: Boolean = false) {
    Row(
        Modifier.fillMaxWidth().heightIn(min = if (LocalLarge.current) 52.dp else 48.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Text(label, color = C.Muted, fontSize = 13.sp, modifier = Modifier.width(if (LocalLarge.current) 76.dp else 72.dp))
        Text(
            value, color = if (set) C.Text else C.Muted, fontSize = bodySize,
            fontWeight = if (strong) FontWeight.Medium else FontWeight.Normal,
            maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f),
        )
        TextAction(action, onAction)
    }
}

@Composable
fun ImagesCard(s: UiState, a: HomeActions, modifier: Modifier = Modifier) {
    Card(modifier) {
        CardLabel("启动镜像")
        ImageRow("内核", s.kernelName(), true, "更换", a.openKernelPicker, strong = true)
        Divider()
        ImageRow(
            "initramfs", s.initramfs ?: "未添加", s.initramfs != null,
            if (s.initramfs != null) "移除" else "添加",
            if (s.initramfs != null) a.removeInitramfs else a.addInitramfs,
        )
        Divider()
        ImageRow(
            "设备树", s.dtb ?: "未添加", s.dtb != null,
            if (s.dtb != null) "移除" else "添加",
            if (s.dtb != null) a.removeDtb else a.addDtb,
        )
    }
}

@Composable
fun OptionsCard(s: UiState, a: HomeActions, modifier: Modifier = Modifier) {
    Card(modifier) {
        CardLabel("启动选项")
        ToggleRow("全内存模式", s.fullMem, a.toggleFullMem, "把 Android 空出的内存都交给 AuxOS")
        Divider()
        ToggleRow("保持显示", s.keepDisplay, a.toggleKeepDisplay, "跳转时不关屏，AuxOS 直接接管")
        Divider()
        ChevronRow("内核命令行", a.openCmdline)
    }
}

@Composable
private fun BootButton(s: UiState, a: HomeActions, modifier: Modifier = Modifier) {
    val large = LocalLarge.current
    FilledButton(
        "启动 AuxOS", a.boot, modifier.fillMaxWidth(), enabled = s.canBoot, icon = Icons.Power,
        height = if (large) 72.dp else 60.dp, fontSize = if (large) 20.sp else 18.sp,
        radius = if (large) 20.dp else 18.dp,
    )
}

@Composable
private fun FadedMark(size: Int) {
    Image(painterResource(R.drawable.auxos_logo), null, Modifier.size(size.dp).alpha(0.14f))
}

@Composable
fun HomePhone(s: UiState, a: HomeActions) {
    Column(Modifier.fillMaxSize().padding(start = 20.dp, end = 20.dp, top = 12.dp, bottom = 24.dp)) {
        Row(Modifier.fillMaxWidth().heightIn(min = 60.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.weight(1f)) { Logo() }
            IconAction(Icons.Settings, "设置", a.openSettings)
        }
        Column(
            Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(vertical = 6.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            RootCard(s.root, a.askRoot)
            ImagesCard(s, a)
            OptionsCard(s, a)
        }
        Spacer(Modifier.size(12.dp))
        BootButton(s, a)
    }
}

@Composable
fun HomePortrait(s: UiState, a: HomeActions) {
    Column(
        Modifier.fillMaxSize().padding(start = 40.dp, end = 40.dp, top = 32.dp, bottom = 40.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp),
    ) {
        Row(Modifier.fillMaxWidth().heightIn(min = 56.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.weight(1f)) { Logo(40.dp, 32.dp) }
            IconAction(Icons.Settings, "设置", a.openSettings, size = 48.dp)
        }
        Column(
            Modifier.weight(1f).verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(20.dp),
        ) {
            Row(horizontalArrangement = Arrangement.spacedBy(20.dp)) {
                Box(Modifier.weight(1f)) { RootCard(s.root, a.askRoot) }
                ImagesCard(s, a, Modifier.weight(1f))
            }
            OptionsCard(s, a)
            Box(Modifier.fillMaxWidth().padding(top = 24.dp), contentAlignment = Alignment.Center) { FadedMark(240) }
        }
        BootButton(s, a)
    }
}

@Composable
fun HomeLand(s: UiState, a: HomeActions) {
    Row(Modifier.fillMaxSize()) {
        Column(
            Modifier
                .width(420.dp)
                .fillMaxHeight()
                .background(C.Pane)
                .padding(start = 32.dp, end = 32.dp, top = 28.dp, bottom = 32.dp),
            verticalArrangement = Arrangement.spacedBy(20.dp),
        ) {
            Box(Modifier.heightIn(min = 48.dp), contentAlignment = Alignment.CenterStart) { Logo(40.dp, 32.dp) }
            Box(Modifier.weight(1f).fillMaxWidth(), contentAlignment = Alignment.Center) { FadedMark(200) }
            RootCard(s.root, a.askRoot)
            BootButton(s, a)
        }
        Box(Modifier.width(1.dp).fillMaxHeight().background(C.Line))
        Column(
            Modifier
                .weight(1f)
                .fillMaxHeight()
                .verticalScroll(rememberScrollState())
                .padding(start = 32.dp, end = 32.dp, top = 28.dp, bottom = 32.dp),
            verticalArrangement = Arrangement.spacedBy(20.dp),
        ) {
            Row(Modifier.fillMaxWidth().heightIn(min = 48.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(
                    "启动配置", color = C.Text, fontSize = 20.sp, fontWeight = FontWeight.Bold,
                    modifier = Modifier.weight(1f).semantics { heading() },
                )
                IconAction(Icons.Settings, "设置", a.openSettings, size = 48.dp)
            }
            Row(horizontalArrangement = Arrangement.spacedBy(20.dp)) {
                ImagesCard(s, a, Modifier.weight(1f))
                OptionsCard(s, a, Modifier.weight(1f))
            }
        }
    }
}
