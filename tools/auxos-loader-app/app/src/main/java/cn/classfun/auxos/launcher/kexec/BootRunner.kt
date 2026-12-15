// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.kexec

import android.content.Context
import cn.classfun.auxos.launcher.data.DeviceInfo
import cn.classfun.auxos.launcher.root.ANDROID_ADB_KEYS
import cn.classfun.auxos.launcher.root.ILoader
import cn.classfun.auxos.launcher.root.ILogSink
import cn.classfun.auxos.launcher.root.Root
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.withContext
import java.io.File

/**
 * The boot, step by step. The steps are the ones the screen shows:
 *
 *  0 check root and the kernel  ->  1 load the kexec module
 *  2 load the images  ->  3 make the tree  ->  4 arm  ->  5 jump
 *
 * Steps 2 to 4 are one akl_load() call; its log moves the step on. The tree
 * is always the running kernel's. Any way out but the jump disarms.
 */
class BootRunner(private val context: Context) {
    companion object {
        const val STEPS = 6
        const val STEP_CHECK = 0
        const val STEP_MODULE = 1
        const val STEP_IMAGES = 2
        const val STEP_TREE = 3
        const val STEP_ARM = 4
        const val STEP_JUMP = 5

        const val MODULE_NAME = "kexec_into_auxos"
        /** present while the module is loaded; it is reached over netlink, not a device */
        const val MODULE_DIR = "/sys/module/$MODULE_NAME"
        /** the module's default trigger: the reboot command that jumps */
        const val TRIGGER = "kexec-into-auxos"
        /**
         * A framework reboot, as the power menu's: PowerManager.reboot() runs
         * ShutdownThread (shutdown broadcast, radios and storage off), then
         * init stops services and calls reboot(2) with the trigger.
         */
        const val JUMP = "svc power reboot $TRIGGER"
        /** a platform camera reserve pool: 0 frees what it holds */
        const val RESERVE_POOL = "/sys/kernel/reserve_pool/enable"
        /** a platform reclaim pool: efficiency 0 stops refills, cleanup frees it */
        const val MI_RECLAIM = "/sys/kernel/mi_reclaim/info"
        /** the pids of every process holding a Gunyah VM open (a VMM such as qcrosvm) */
        const val FIND_VMS = "vms=; for p in /proc/[0-9]*; do " +
            "if ls -l \$p/fd 2>/dev/null | grep -q anon_inode:gunyah-vm && " +
            "tr '\\0' ' ' < \$p/cmdline 2>/dev/null | grep -qE '(^|/)qcrosvm( |$)'; then " +
            "vms=\"\$vms \${p#/proc/}\"; fi; done"
        /** up to 10 s for those processes to exit: their VM is stopped and reclaimed on the way out */
        const val WAIT_VMS = "for i in \$(seq 100); do left=; for v in \$vms; do " +
            "if [ -d /proc/\$v ]; then left=1; fi; done; if [ -z \"\$left\" ]; then break; fi; sleep 0.1; done"
        const val TRACEFS = "/sys/kernel/tracing"
        /** every tracing instance removed (or, if one is still open, shrunk), the top ring buffer shrunk */
        const val DROP_TRACE = "for i in $TRACEFS/instances/*; do if [ -d \"\$i\" ]; then " +
            "rmdir \"\$i\" 2>/dev/null || echo 1 > \"\$i/buffer_size_kb\"; fi; done; " +
            "if [ -w $TRACEFS/buffer_size_kb ]; then echo 1 > $TRACEFS/buffer_size_kb; fi"
        /** every PCI function bound to a driver, bridges and storage aside, unbound */
        const val UNBIND_PCI = "for d in /sys/bus/pci/devices/*; do " +
		    "class=\$(cat \$d/class); case \$class in 0x0604*|0x01*) continue;; esac; " +
            "if [ -e \$d/driver ]; then echo \${d##*/} > \$d/driver/unbind; fi; done"
    }

    data class Plan(
        val kernel: File,
        val initramfs: File?,
        /** hand Android's authorized adb hosts (ANDROID_ADB_KEYS) over to AuxOS */
        val adbKeys: Boolean,
        val cmdline: String,
        val fullMem: Boolean,
        val keepDisplay: Boolean,
        val device: DeviceInfo,
        /** the module for this kernel's GKI generation, null when none ships */
        val module: File?,
        val moduleSrcversion: String?,
        val kernelSha256: String?,
        val initramfsSha256: String?,
        val outTree: File?,
    )

    interface Listener {
        fun step(step: Int)
        fun log(line: String, error: Boolean)
        /** last thing before the jump, which reboots: keep the log now */
        suspend fun beforeJump()
    }

    class Failed(message: String) : Exception(message)

    private fun validDigest(value: String?) = value != null && value.matches(Regex("[0-9a-f]{64}"))

    /**
     * Runs the steps up to the jump. [canJump] is asked once armed: false
     * leaves the module armed-then-disarmed and returns without jumping.
     */
    suspend fun run(plan: Plan, listener: Listener, canJump: () -> Boolean) {
        listener.step(STEP_CHECK)
        val id = Root.sh("id -u")
        if (!id.ok || id.out.firstOrNull()?.trim() != "0") throw Failed("没有 root 权限")
        listener.log("$ id -u: 0", false)
        listener.log("kernel ${plan.device.kernelRelease}", false)
        val kmi = plan.device.kmi ?: throw Failed("不是 GKI 内核：${plan.device.kernelRelease}")
        val module = plan.module?.takeIf { it.isFile } ?: throw Failed("没有适用于 $kmi 的内核模块")
        if (!plan.kernel.isFile) throw Failed("找不到内核镜像")
        if (!validDigest(plan.kernelSha256) ||
            (plan.initramfs != null && !validDigest(plan.initramfsSha256)) ||
            plan.moduleSrcversion.isNullOrBlank()
        ) throw Failed("APK asset digest is missing")
        listener.log("kmi $kmi, module ${module.name}", false)
        currentCoroutineContext().ensureActive()

        val (loader, conn) = Root.bindLoader(context)
        val sink = object : ILogSink.Stub() {
            override fun line(level: Int, msg: String) {
                listener.log(msg, level == NativeLoader.ERROR)
                when {
                    msg.startsWith("bootargs") -> listener.step(STEP_TREE)
                    msg.startsWith("Image     [") -> listener.step(STEP_ARM)
                }
            }
        }
        var jumped = false
        try {
            // a plan left armed by an earlier run would refuse this one (EBUSY)
            if (Root.sh("[ -d $MODULE_DIR ]").ok)
                withContext(NonCancellable + Dispatchers.IO) { loader.disarm(sink) }

            listener.step(STEP_MODULE)
            loadModule(loader, sink, module, plan.keepDisplay, plan.moduleSrcversion ?: "", listener)
            currentCoroutineContext().ensureActive()

            listener.step(STEP_IMAGES)
            val r = withContext(Dispatchers.IO) {
                loader.load(
                    plan.kernel.absolutePath,
                    plan.kernelSha256,
                    plan.initramfs?.absolutePath,
                    plan.initramfsSha256,
                    if (plan.adbKeys) ANDROID_ADB_KEYS else null,
                    plan.cmdline,
                    plan.outTree?.absolutePath,
                    plan.fullMem,
                    false,
                    sink,
                )
            }
            if (r != NativeLoader.OK) throw Failed("载入失败（$r）")
            listener.step(STEP_ARM)
            if (!canJump()) throw Failed("已取消")

            listener.step(STEP_JUMP)
            // full-memory mode hands AuxOS every page Android provably owns at
            // the jump: write back, drop the page cache and compact first. A
            // some platforms keep camera reserve and reclaim pools
            // allocated; turned off, their pages go back to the free lists. A
            // Gunyah VM keeps the memory lent to it until its VMM exits: end each
            // VMM, so its driver stops the VM and takes that memory back. The
            // tracing ring buffers (vendor instances and the top one) give
            // their pages back when removed or shrunk. A PCI device's driver
            // frees the memory it lent the device (a WLAN card's firmware
            // memory, MHI tables, rings) only when it is unbound: unbind every
            // PCI function but the bridges. Wi-Fi is not switched off, which
            // would stay off in Android's settings after the return.
            if (plan.fullMem) {
                Root.sh(
                    FIND_VMS,
                    "if [ -n \"\$vms\" ]; then kill -TERM \$vms; fi",
                    WAIT_VMS,
                    "sync",
                    "if [ -w $RESERVE_POOL ]; then echo 0 > $RESERVE_POOL; fi",
                    "if [ -w $MI_RECLAIM ]; then echo 'efficiency 0' > $MI_RECLAIM; echo cleanup > $MI_RECLAIM; fi",
                    DROP_TRACE,
                    UNBIND_PCI,
                    "echo 3 > /proc/sys/vm/drop_caches",
                    "echo 1 > /proc/sys/vm/compact_memory",
                )
                listener.log(
                    "vm: qcrosvm VMMs stopped to reclaim guest-lent RAM; synced, vendor pools off, " +
                        "tracing dropped, non-storage PCI drivers unbound, caches dropped, memory compacted",
                    false,
                )
            }
            listener.log("reboot: framework reboot, $TRIGGER", false)
            listener.beforeJump()
            val jump = Root.sh(JUMP)
            if (!jump.ok) throw Failed("跳转失败：${jump.err.joinToString(" ")}")
            jumped = true
        } finally {
            // failed, cancelled or refused: never leave a plan armed behind
            if (!jumped) {
                withContext(NonCancellable + Dispatchers.IO) {
                    runCatching { loader.disarm(sink) }
                }
            }
            Root.unbind(conn)
        }
    }

    /**
     * Loads the module unless it is in with the wanted parameters already.
     * Its parameters are read-only once loaded, so a different
     * skip_shutdown means disarm, rmmod and load again.
     */
    private suspend fun loadModule(
        loader: ILoader,
        sink: ILogSink,
        module: File,
        keepDisplay: Boolean,
        moduleSrcversion: String,
        listener: Listener,
    ) {
        // qcom_scm's shutdown hook sets download mode NODUMP and halts the SPMI
        // PMIC arbiter AuxOS needs; msm_drm's turns the panel off
        val want = if (keepDisplay) "qcom_scm,msm_drm" else "qcom_scm"
        val p = "/sys/module/$MODULE_NAME/parameters"
        val loaded = Root.sh("[ -d $MODULE_DIR ]").ok
        if (loaded) {
            val state = Root.sh("cat $p/skip_shutdown $p/trigger $MODULE_DIR/srcversion")
            val have = state.out.map { it.trim() }
            val wantedState = listOf(want, TRIGGER, moduleSrcversion)
            // a module loaded for something else (another trigger) would ignore our reboot command
            if (state.ok && have == wantedState) {
                listener.log("kexec-into-auxos: already loaded", false)
                return
            }
            listener.log("kexec-into-auxos: reloading (skip_shutdown=$want trigger=$TRIGGER)", false)
            withContext(Dispatchers.IO) { loader.disarm(sink) }
            val rm = Root.sh("rmmod $MODULE_NAME")
            if (!rm.ok) throw Failed("无法卸载旧的内核模块：${rm.err.joinToString(" ")}")
        }
        val params = "skip_shutdown=$want"
        val r = withContext(Dispatchers.IO) {
            loader.insmod(module.absolutePath, params, sink)
        }
        if (r != NativeLoader.OK) throw Failed("内核模块载入失败（$r）")
        // init_module() returns once the netlink family is registered: no node to wait for
        if (!Root.sh("[ -d $MODULE_DIR ]").ok) throw Failed("$MODULE_NAME 没有载入")
    }
}
