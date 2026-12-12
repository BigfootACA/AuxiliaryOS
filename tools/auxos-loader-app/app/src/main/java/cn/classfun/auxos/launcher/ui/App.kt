package cn.classfun.auxos.launcher.ui

import android.content.Intent
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import cn.classfun.auxos.launcher.LauncherViewModel
import cn.classfun.auxos.launcher.Overlay
import cn.classfun.auxos.launcher.Page
import cn.classfun.auxos.launcher.data.ImageKind
import kotlinx.coroutines.delay

/** Window width classes: < 600 dp phone, < 840 dp portrait tablet, else landscape. */
enum class Layout { Phone, Portrait, Land }

@Composable
fun LauncherApp(vm: LauncherViewModel) {
    val s by vm.state.collectAsStateWithLifecycle()
    val context = LocalContext.current

    // one picker; which kind it imports, and whether to select it, is set before launching
    var pending by remember { mutableStateOf<Pair<ImageKind, Boolean>?>(null) }
    val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val p = pending
        pending = null
        if (uri != null && p != null) vm.import(p.first, uri, p.second)
    }
    fun pick(kind: ImageKind, select: Boolean) {
        pending = kind to select
        picker.launch(arrayOf("*/*"))
    }

    val home = HomeActions(
        askRoot = vm::requestRoot,
        openSettings = vm::openSettings,
        openKernelPicker = vm::openKernelPicker,
        addInitramfs = { pick(ImageKind.Initramfs, true) },
        removeInitramfs = { vm.setInitramfs(null) },
        addDtb = { pick(ImageKind.Dtb, true) },
        removeDtb = { vm.setDtb(null) },
        toggleFullMem = vm::toggleFullMem,
        toggleKeepDisplay = vm::toggleKeepDisplay,
        openCmdline = {},  // set per layout below
        boot = vm::askBoot,
    )
    val settings = SettingsActions(
        back = vm::goHome,
        pickSection = vm::pickSection,
        toggleFullMem = vm::toggleFullMem,
        toggleKeepDisplay = vm::toggleKeepDisplay,
        openCmdline = { vm.openCmdline(Page.Settings) },
        import = { kind -> pick(kind, false) },
        delete = vm::delete,
        openLog = vm::openLog,
        exportLog = {
            val text = vm.readLastLog()
            if (text.isNotEmpty()) {
                val send = Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, text)
                context.startActivity(Intent.createChooser(send, "导出日志"))
            }
        },
    )
    val cmdline = CmdlineActions(
        edit = vm::editCmdline,
        reset = vm::resetCmdline,
        save = { if (vm.saveCmdline()) vm.closeCmdline() },
        back = vm::closeCmdline,
    )
    val boot = BootActions(cancel = vm::cancelBoot)

    // back: overlay, then page, then the app
    BackHandler(enabled = s.boot == null && (s.overlay != Overlay.None || s.page != Page.Home)) {
        when {
            s.overlay != Overlay.None -> vm.closeOverlay()
            s.page == Page.Log -> vm.closeLog()
            s.page == Page.Cmdline -> vm.closeCmdline()
            else -> vm.goHome()
        }
    }

    LaunchedEffect(s.message) {
        if (s.message != null) {
            delay(5000)
            vm.dismissMessage()
        }
    }

    Box(Modifier.fillMaxSize().background(C.Ground)) {
        BoxWithConstraints(Modifier.fillMaxSize().safeDrawingPadding()) {
            val layout = when {
                maxWidth < 600.dp -> Layout.Phone
                maxWidth < 840.dp -> Layout.Portrait
                else -> Layout.Land
            }
            val tablet = layout != Layout.Phone
            val homeHere = HomeActions(
                home.askRoot, home.openSettings, home.openKernelPicker,
                home.addInitramfs, home.removeInitramfs, home.addDtb, home.removeDtb,
                home.toggleFullMem, home.toggleKeepDisplay,
                // the tablet edits the command line as a settings section
                openCmdline = if (tablet) vm::openCmdlineSection else ({ vm.openCmdline(Page.Home) }),
                boot = home.boot,
            )
            CompositionLocalProvider(LocalLarge provides tablet) {
                val b = s.boot
                when {
                    b != null -> when (layout) {
                        Layout.Phone -> BootPhone(s, b, boot)
                        Layout.Portrait -> BootPortrait(s, b, boot)
                        Layout.Land -> BootLand(s, b, boot)
                    }
                    s.page == Page.Log -> LogPage(vm.readLastLog(), vm::closeLog)
                    s.page == Page.Settings || (tablet && s.page == Page.Cmdline) -> if (tablet) {
                        SettingsTablet(
                            s, settings, cmdline,
                            navWidth = if (layout == Layout.Land) 300.dp else 260.dp,
                            textHeight = if (layout == Layout.Land) 200.dp else 320.dp,
                        )
                    } else {
                        SettingsPhone(s, settings)
                    }
                    s.page == Page.Cmdline -> CmdlinePhone(s, cmdline)
                    else -> when (layout) {
                        Layout.Phone -> HomePhone(s, homeHere)
                        Layout.Portrait -> HomePortrait(s, homeHere)
                        Layout.Land -> HomeLand(s, homeHere)
                    }
                }
                if (b == null && s.page == Page.Home) when (s.overlay) {
                    Overlay.KernelPicker -> KernelPicker(
                        s, sheet = !tablet,
                        select = vm::selectKernel,
                        importKernel = { pick(ImageKind.Kernel, true) },
                        close = vm::closeOverlay,
                    )
                    Overlay.Confirm -> ConfirmDialog(s, sheetWidth = !tablet, onCancel = vm::closeOverlay, onBoot = vm::startBoot)
                    Overlay.None -> Unit
                }
                s.message?.let { Notice(it, vm::dismissMessage) }
            }
        }
    }
}
