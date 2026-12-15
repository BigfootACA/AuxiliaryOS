// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.root

import android.content.Intent
import android.os.Binder
import android.os.IBinder
import android.os.Process
import android.os.RemoteException
import cn.classfun.auxos.launcher.data.DeviceInfo
import cn.classfun.auxos.launcher.kexec.NativeLoader
import com.topjohnwu.superuser.ipc.RootService
import java.io.File
import java.io.IOException

/** Android's list of the hosts it lets in over adb, the only adb_keys handed over. */
const val ANDROID_ADB_KEYS = "/data/misc/adb/adb_keys"

/**
 * Runs as root (libsu starts it through app_process) and holds the loader:
 * libauxkexec-load.jni.so is only ever loaded in this process.
 */
class LoaderService : RootService() {
    private val assetDigests: Map<String, String> by lazy { readAssetDigests() }

    override fun onBind(intent: Intent): IBinder = object : ILoader.Stub() {
        override fun version(): String {
            checkCaller()
            return NativeLoader.version()
        }

        override fun insmod(module: String, params: String?, sink: ILogSink?): Int {
            checkCaller()
            checkRootService()
            val path = inside(module, "modules")
            val kmi = DeviceInfo.current().kmi
                ?: throw SecurityException("running kernel has no module KMI")
            val expectedPath = File(filesDir, "modules/$kmi/kexec-into-auxos.ko").absolutePath
            if (path != expectedPath) throw SecurityException("module does not match the running kernel")
            val relative = File(path).relativeTo(filesDir).invariantSeparatorsPath
            val digest = assetDigest(relative)
            return NativeLoader.insmod(path, params ?: "", digest, applicationInfo.uid, forward(sink))
        }

        override fun load(
            image: String,
            imageSha256: String?,
            initramfs: String?,
            initramfsSha256: String?,
            adbKeys: String?,
            cmdline: String,
            outTree: String?,
            fullMem: Boolean,
            dryRun: Boolean,
            sink: ILogSink?,
        ): Int {
            checkCaller()
            checkRootService()
            if (adbKeys != null && adbKeys != ANDROID_ADB_KEYS)
                throw SecurityException("adb keys come only from $ANDROID_ADB_KEYS")
            val builtinPath = File(filesDir, "builtin/kernel").absolutePath
            val imagePath = if (image == builtinPath) inside(image, "builtin") else inside(image, "images")
            val initramfsPath = initramfs?.let { inside(it, "images") }
            val expectedImageSha256 = if (imagePath == builtinPath) {
                assetDigest("builtin/kernel")
            } else {
                imageSha256
            }
            if (expectedImageSha256 == null || (initramfsPath != null && initramfsSha256 == null))
                throw SecurityException("payload digest metadata is missing")
            val treePath = outTree?.let { inside(it, "logs") }
            return NativeLoader.load(
                image = imagePath,
                imageSha256 = expectedImageSha256,
                initramfs = initramfsPath,
                initramfsSha256 = initramfsSha256,
                adbKeys = adbKeys,
                cmdline = cmdline,
                outTree = treePath,
                autoPlace = true,
                imageAddr = 0,
                fullMem = fullMem,
                ramMb = 0,
                fileOwner = applicationInfo.uid,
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

    private fun checkRootService() {
        if (Process.myUid() != 0) throw SecurityException("loader service is not root")
    }

    private fun readAssetDigests(): Map<String, String> = try {
        assets.open("asset-manifest.txt").bufferedReader().useLines { lines ->
            lines.filter { it.isNotBlank() }.associate { line ->
                val fields = line.split(' ')
                if (fields.size != 3 || !fields[1].matches(Regex("[0-9a-f]{64}")))
                    throw IOException("invalid asset manifest row")
                fields[0] to fields[1]
            }
        }
    } catch (e: IOException) {
        throw SecurityException("signed APK asset manifest is unavailable", e)
    }

    private fun assetDigest(path: String): String =
        assetDigests[path] ?: throw SecurityException("no signed APK digest for $path")

    /** Require an absolute path under the requested app-private directories. */
    private fun inside(path: String, vararg dirs: String): String {
        val input = File(path)
        if (!input.isAbsolute) throw SecurityException("$path is not an absolute path")
        val file = input.absoluteFile
        for (dir in dirs) {
            val root = File(filesDir, dir).absoluteFile
            if (file.path.startsWith(root.path + File.separator)) return file.path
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
