// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.root

import android.content.Intent
import android.os.Binder
import android.os.IBinder
import android.os.RemoteException
import cn.classfun.auxos.launcher.kexec.NativeLoader
import com.topjohnwu.superuser.ipc.RootService
import java.io.File

/** Android's list of the hosts it lets in over adb, the only adb_keys handed over. */
const val ANDROID_ADB_KEYS = "/data/misc/adb/adb_keys"

/**
 * Runs as root (libsu starts it through app_process) and holds the loader:
 * libauxkexec-load.jni.so is only ever loaded in this process.
 */
class LoaderService : RootService() {
    override fun onBind(intent: Intent): IBinder = object : ILoader.Stub() {
        override fun version(): String {
            checkCaller()
            return NativeLoader.version()
        }

        override fun insmod(module: String, params: String?, sink: ILogSink?): Int {
            checkCaller()
            return NativeLoader.insmod(inside(module, "modules"), params ?: "", forward(sink))
        }

        override fun load(
            image: String,
            initramfs: String?,
            adbKeys: String?,
            cmdline: String,
            outTree: String?,
            fullMem: Boolean,
            dryRun: Boolean,
            sink: ILogSink?,
        ): Int {
            checkCaller()
            if (adbKeys != null && adbKeys != ANDROID_ADB_KEYS)
                throw SecurityException("adb keys come only from $ANDROID_ADB_KEYS")
            return NativeLoader.load(
                image = inside(image, "builtin", "images"),
                initramfs = initramfs?.let { inside(it, "images") },
                adbKeys = adbKeys,
                cmdline = cmdline,
                outTree = outTree?.let { inside(it, "logs") },
                autoPlace = true,
                imageAddr = 0,
                fullMem = fullMem,
                ramMb = 0,
                dryRun = dryRun,
                log = forward(sink),
            )
        }

        override fun disarm(sink: ILogSink?): Int {
            checkCaller()
            return NativeLoader.disarm(forward(sink))
        }
    }

    /** Only this app, the one libsu started the service for, may call it. */
    private fun checkCaller() {
        val caller = Binder.getCallingUid()
        if (caller != applicationInfo.uid)
            throw SecurityException("uid $caller may not use the loader")
    }

    /**
     * The path, made canonical, when it lies in one of the app's own
     * directories under filesDir; anything else is refused.
     */
    private fun inside(path: String, vararg dirs: String): String {
        val file = File(path).canonicalFile
        for (dir in dirs) {
            val root = File(filesDir, dir).canonicalFile
            if (file.path.startsWith(root.path + File.separator))
                return file.path
        }
        throw SecurityException("$path is outside the app's ${dirs.joinToString()} storage")
    }

    private fun forward(sink: ILogSink?) = NativeLoader.Log { level, msg ->
        try {
            sink?.line(level, msg)
        } catch (_: RemoteException) {
            // the app went away; the loader carries on and its result still counts
        }
    }
}
