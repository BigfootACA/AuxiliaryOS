// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher

import android.app.Application
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import cn.classfun.auxos.launcher.data.DeviceInfo
import cn.classfun.auxos.launcher.data.ImageKind
import cn.classfun.auxos.launcher.data.ImageStore
import cn.classfun.auxos.launcher.data.Prefs
import cn.classfun.auxos.launcher.data.StoredImage
import cn.classfun.auxos.launcher.kexec.BootRunner
import cn.classfun.auxos.launcher.root.Root
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

enum class RootState { None, Asking, Granted, Denied }
enum class Page { Home, Settings, Cmdline, Log }
enum class Section { Options, Cmdline, Images, Logs, About }
enum class Overlay { None, KernelPicker, Confirm }

data class BootUi(
    val step: Int = 0,
    val logs: List<String> = emptyList(),
    val error: String? = null,
)

data class UiState(
    val root: RootState = RootState.None,
    val device: DeviceInfo = DeviceInfo.current(),
    /** null: the built-in AuxOS */
    val kernel: String? = null,
    val initramfs: String? = null,
    val keepDisplay: Boolean = true,
    /** hand Android's authorized adb hosts over to AuxOS */
    val adbKeys: Boolean = true,
    val cmdline: String = Prefs.DEFAULT_CMDLINE,
    val page: Page = Page.Home,
    /** where the command line page returns to */
    val cmdFrom: Page = Page.Home,
    val section: Section = Section.Options,
    val overlay: Overlay = Overlay.None,
    val kernels: List<StoredImage> = emptyList(),
    val initramfses: List<StoredImage> = emptyList(),
    val hasBuiltin: Boolean = false,
    val builtinVersion: String? = null,
    val builtinReady: Boolean = false,
    val moduleKmis: List<String> = emptyList(),
    val boot: BootUi? = null,
    val lastLogTime: String? = null,
    val message: String? = null,
) {
    val supported: Boolean get() = device.kmi != null && device.kmi in moduleKmis
    val kernelReady: Boolean get() = if (kernel == null) builtinReady else kernels.any { it.name == kernel }
    val canBoot: Boolean get() = root == RootState.Granted && kernelReady && boot == null
}

class LauncherViewModel(app: Application) : AndroidViewModel(app) {
    private val prefs = Prefs(app)
    val store = ImageStore(app, prefs)
    private val runner = BootRunner(app)
    private var bootJob: Job? = null
    @Volatile
    private var cancelled = false

    private val _state = MutableStateFlow(
        UiState(
            kernel = prefs.kernel,
            initramfs = prefs.initramfs,
            keepDisplay = prefs.keepDisplay,
            adbKeys = prefs.adbKeys,
            cmdline = prefs.cmdline,
            hasBuiltin = store.hasBuiltin,
            builtinVersion = store.builtinVersion,
            moduleKmis = store.moduleKmis,
        )
    )
    val state: StateFlow<UiState> = _state.asStateFlow()

    init {
        refreshImages()
        viewModelScope.launch {
            val ok = runCatching { store.unpackBuiltin() }
            _state.update {
                it.copy(
                    builtinReady = ok.getOrDefault(false),
                    message = ok.exceptionOrNull()?.let { e -> "内置 AuxOS 解压失败：${e.message}" },
                )
            }
        }
        // a grant from an earlier run needs no new prompt
        if (Root.granted() == true) requestRoot()
    }

    private fun refreshImages() {
        val last = store.lastLog.takeIf { it.isFile }?.lastModified()?.let {
            SimpleDateFormat("MM-dd HH:mm", Locale.ROOT).format(Date(it))
        }
        _state.update { s ->
            val kernels = store.list(ImageKind.Kernel)
            s.copy(
                kernels = kernels,
                initramfses = store.list(ImageKind.Initramfs),
                // keep a missing selection so startBoot reports the deleted image
                kernel = s.kernel,
                initramfs = s.initramfs,
                lastLogTime = last,
            )
        }
    }

    fun requestRoot() {
        if (_state.value.root == RootState.Asking) return
        _state.update { it.copy(root = RootState.Asking) }
        viewModelScope.launch {
            val ok = Root.request()
            _state.update { it.copy(root = if (ok) RootState.Granted else RootState.Denied) }
        }
    }

    // navigation
    fun openSettings() = _state.update { it.copy(page = Page.Settings, overlay = Overlay.None) }
    fun goHome() = _state.update { it.copy(page = Page.Home) }
    fun openCmdline(from: Page) =
        _state.update { it.copy(page = Page.Cmdline, cmdFrom = from, section = Section.Cmdline) }
    fun openCmdlineSection() =
        _state.update { it.copy(page = Page.Settings, section = Section.Cmdline, cmdFrom = Page.Home) }
    fun closeCmdline() = _state.update { it.copy(page = it.cmdFrom) }
    fun pickSection(s: Section) = _state.update { it.copy(section = s, cmdFrom = Page.Settings) }
    fun openLog() = _state.update { it.copy(page = Page.Log) }
    fun closeLog() = _state.update { it.copy(page = Page.Settings) }
    fun openKernelPicker() = _state.update { it.copy(overlay = Overlay.KernelPicker) }
    fun closeOverlay() = _state.update { it.copy(overlay = Overlay.None) }
    fun dismissMessage() = _state.update { it.copy(message = null) }

    // choices
    fun selectKernel(name: String?) {
        prefs.kernel = name
        _state.update { it.copy(kernel = name) }
    }

    fun setInitramfs(name: String?) {
        prefs.initramfs = name
        _state.update { it.copy(initramfs = name) }
    }

    fun toggleAdbKeys() {
        val v = !_state.value.adbKeys
        prefs.adbKeys = v
        _state.update { it.copy(adbKeys = v) }
    }

    fun toggleKeepDisplay() {
        val v = !_state.value.keepDisplay
        prefs.keepDisplay = v
        _state.update { it.copy(keepDisplay = v) }
    }

    fun editCmdline(v: String) = _state.update { it.copy(cmdline = v) }

    fun saveCmdline(): Boolean {
        val c = _state.value.cmdline
        if (cmdlineError(c) != null) return false
        prefs.cmdline = c.trim()
        _state.update { it.copy(cmdline = c.trim()) }
        return true
    }

    fun resetCmdline() = _state.update { it.copy(cmdline = Prefs.DEFAULT_CMDLINE) }

    /** Imports a picked file, then selects it where that makes sense. */
    fun import(kind: ImageKind, uri: Uri, select: Boolean) {
        viewModelScope.launch {
            val name = runCatching { store.import(kind, uri) }
            name.exceptionOrNull()?.let { e ->
                _state.update { it.copy(message = "导入失败：${e.message}") }
                return@launch
            }
            refreshImages()
            if (select) when (kind) {
                ImageKind.Kernel -> selectKernel(name.getOrThrow())
                ImageKind.Initramfs -> setInitramfs(name.getOrThrow())
            }
        }
    }

    fun delete(image: StoredImage) {
        store.delete(image.kind, image.name)
        refreshImages()
        prefs.kernel = _state.value.kernel
        prefs.initramfs = _state.value.initramfs
    }

    // boot
    fun askBoot() {
        if (_state.value.canBoot) _state.update { it.copy(overlay = Overlay.Confirm) }
    }

    fun startBoot() {
        val s = _state.value
        if (bootJob?.isActive == true) return
        // one line for the kernel, whatever the text box held
        val cmdline = s.cmdline.split(Regex("\\s+")).filter { it.isNotEmpty() }.joinToString(" ")
        val problem = cmdlineError(cmdline)
        if (problem != null) {
            _state.update { it.copy(overlay = Overlay.None, message = "命令行无效：$problem") }
            return
        }
        cancelled = false
        _state.update { it.copy(overlay = Overlay.None, boot = BootUi()) }
        bootJob = viewModelScope.launch {
            val listener = object : BootRunner.Listener {
                override fun step(step: Int) = _state.update { st ->
                    st.boot?.let { b -> st.copy(boot = b.copy(step = maxOf(b.step, step))) } ?: st
                }

                override fun log(line: String, error: Boolean) = _state.update { st ->
                    st.boot?.let { b -> st.copy(boot = b.copy(logs = b.logs + line)) } ?: st
                }

                override suspend fun beforeJump() {
                    saveLog()
                }
            }
            try {
                val plan = withContext(Dispatchers.IO) {
                    val images = selectBootImages(s.kernel, s.initramfs, store.builtinKernel) { kind, name ->
                        store.find(kind, name)
                    }
                    val (kernel, initramfs) = when (images) {
                        is BootImageSelection.Ready -> images.kernel to images.initramfs
                        is BootImageSelection.Missing -> throw BootRunner.Failed(images.message)
                    }
                    BootRunner.Plan(
                        kernel = kernel,
                        initramfs = initramfs,
                        adbKeys = s.adbKeys,
                        cmdline = cmdline,
                        fullMem = true,
                        keepDisplay = s.keepDisplay,
                        device = s.device,
                        module = s.device.kmi?.let { store.module(it) },
                        moduleSrcversion = s.device.kmi?.let {
                            store.moduleSrcversion("modules/$it/kexec-into-auxos.ko")
                        },
                        kernelSha256 = if (store.verifyStored(kernel)) store.sha256(kernel) else null,
                        initramfsSha256 = initramfs?.let {
                            if (store.verifyStored(it)) store.sha256(it) else null
                        },
                        outTree = store.lastTree,
                    )
                }
                runner.run(plan, listener) { !cancelled }
            } catch (e: CancellationException) {
                saveLog()
                throw e
            } catch (e: Exception) {
                _state.update { st -> st.copy(boot = st.boot?.copy(error = e.message ?: e.toString())) }
            }
            saveLog()
        }
    }

    /** Only before the module is armed (step 4); the screen hides it after. */
    fun cancelBoot() {
        val b = _state.value.boot ?: return
        if (b.error != null) {
            _state.update { it.copy(boot = null) }
            refreshImages()
            return
        }
        if (b.step >= BootRunner.STEP_ARM) return
        cancelled = true
        if (b.step < BootRunner.STEP_IMAGES) bootJob?.cancel()
        _state.update { it.copy(boot = null) }
        refreshImages()
    }

    private suspend fun saveLog() = withContext(Dispatchers.IO) {
        val logs = _state.value.boot?.logs ?: return@withContext
        runCatching { store.lastLog.writeText(logs.joinToString("\n", postfix = "\n")) }
    }

    fun readLastLog(): String =
        runCatching { store.lastLog.readText() }.getOrDefault("")

    companion object {
        const val CMDLINE_MAX = 2048
        private const val REQUIRED_CMDLINE_TOKEN = "qcom_ufs.readonly=1"

        private fun cmdlinePolicyError(c: String): String? {
            val tokens = c.split(Regex("[\\t-\\r ]+")).filter { it.isNotEmpty() }
            val readonly = tokens.filter { it.substringBefore('=') == "qcom_ufs.readonly" }
            if (readonly != listOf(REQUIRED_CMDLINE_TOKEN)) return "必须且只能包含 $REQUIRED_CMDLINE_TOKEN"
            for (token in tokens) {
                val key = if (token.length >= 2 && token.substring(0, 2).equals("no", ignoreCase = true))
                    token.substring(2) else token
                when {
                    key == "debug" || key == "verbose" ||
                        key.startsWith("debug=") || key.startsWith("verbose=") ->
                        return "不允许 debug 或 verbose 参数"
                    token.startsWith("loglevel=") -> {
                        val raw = token.substringAfter('=')
                        val value = raw.toIntOrNull()
                        if (raw.isEmpty() || raw.any { it !in '0'..'9' } || value == null || value !in 0..6)
                            return "loglevel 必须是 0–6"
                    }
                }
            }
            return null
        }

        fun cmdlineError(c: String): String? = when {
            c.any { it.code !in 0x20..0x7e && it != '\n' } -> "只能使用 ASCII 字符"
            c.length > CMDLINE_MAX -> "超过 $CMDLINE_MAX 字节"
            else -> cmdlinePolicyError(c)
        }
    }
}
