package cn.classfun.auxos.launcher.root

import android.content.Intent
import android.os.IBinder
import android.os.RemoteException
import cn.classfun.auxos.launcher.kexec.NativeLoader
import com.topjohnwu.superuser.ipc.RootService

/** Android's list of the hosts it lets in over adb, the only adb_keys handed over. */
const val ANDROID_ADB_KEYS = "/data/misc/adb/adb_keys"

/**
 * Runs as root (libsu starts it through app_process) and holds the loader:
 * libauxkexec-load.jni.so is only ever loaded in this process.
 */
class LoaderService : RootService() {
    override fun onBind(intent: Intent): IBinder = object : ILoader.Stub() {
        override fun version(): String = NativeLoader.version()

        override fun insmod(module: String, params: String?, sink: ILogSink?): Int =
            NativeLoader.insmod(module, params ?: "", forward(sink))

        override fun load(
            image: String,
            initramfs: String?,
            adbKeys: String?,
            cmdline: String,
            outTree: String?,
            fullMem: Boolean,
            dryRun: Boolean,
            sink: ILogSink?,
        ): Int = NativeLoader.load(
            image = image,
            initramfs = initramfs,
            adbKeys = adbKeys,
            cmdline = cmdline,
            outTree = outTree,
            autoPlace = true,
            imageAddr = 0,
            fullMem = fullMem,
            ramMb = 0,
            dryRun = dryRun,
            log = forward(sink),
        )

        override fun disarm(sink: ILogSink?): Int = NativeLoader.disarm(forward(sink))
    }

    private fun forward(sink: ILogSink?) = NativeLoader.Log { level, msg ->
        try {
            sink?.line(level, msg)
        } catch (_: RemoteException) {
            // the app went away; the loader carries on and its result still counts
        }
    }
}
