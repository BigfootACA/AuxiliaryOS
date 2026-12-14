// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.data

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import com.github.luben.zstd.ZstdInputStream
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File
import java.io.IOException

enum class ImageKind(val dir: String) { Kernel("kernel"), Initramfs("initramfs") }

data class StoredImage(val kind: ImageKind, val name: String, val file: File)

/**
 * The files the loader is given, all in the app's own storage (root reads
 * them from there):
 *
 *  - builtin/kernel                 the built-in AuxOS, unpacked on first run
 *                                   from assets/builtin/kernel.zst
 *  - modules/<kmi>/kexec-into-auxos.ko  one kexec module per GKI generation,
 *                                   from assets/modules/<kmi>/
 *  - images/<kind>/<name>           kernels and initramfs imported; the tree
 *                                   is always the running kernel's
 *  - logs/                          the last boot's log and edited tree
 */
class ImageStore(private val context: Context, private val prefs: Prefs) {
    private val files = context.filesDir
    val builtinKernel = File(files, "builtin/kernel")
    val logDir = File(files, "logs").apply { mkdirs() }
    val lastLog = File(logDir, "last-boot.log")
    val lastTree = File(logDir, "last-boot.dtb")

    /** The built-in AuxOS's version (assets/builtin/version.txt), null without one. */
    val builtinVersion: String? by lazy {
        runCatching {
            context.assets.open("builtin/version.txt").bufferedReader().use { it.readText().trim() }
        }.getOrNull()?.takeIf { it.isNotEmpty() }
    }

    val hasBuiltin: Boolean
        get() = builtinVersion != null

    /** GKI generations a module ships for, like "android15-6.6". */
    val moduleKmis: List<String> by lazy {
        runCatching { context.assets.list("modules")?.toList() }.getOrNull().orEmpty().sorted()
    }

    fun module(kmi: String): File = File(files, "modules/$kmi/kexec-into-auxos.ko")

    /**
     * Unpacks the built-in AuxOS and the modules when this install has not
     * unpacked them yet: an update may change a module and keep the built-in
     * version, so the install time is part of the key. Safe to call on every
     * start.
     */
    suspend fun unpackBuiltin(): Boolean = withContext(Dispatchers.IO) {
        val builtin = builtinVersion ?: return@withContext false
        val installed = context.packageManager.getPackageInfo(context.packageName, 0).lastUpdateTime
        val version = "$builtin@$installed"
        if (prefs.builtinUnpacked == version && builtinKernel.isFile &&
            moduleKmis.all { module(it).isFile }
        ) return@withContext true
        builtinKernel.parentFile?.mkdirs()
        val tmp = File(builtinKernel.parentFile, "kernel.tmp")
        context.assets.open("builtin/kernel.zst").use { raw ->
            ZstdInputStream(raw.buffered()).use { zin ->
                tmp.outputStream().use { zin.copyTo(it, 1 shl 20) }
            }
        }
        if (!tmp.renameTo(builtinKernel)) throw IOException("cannot place $builtinKernel")
        for (kmi in moduleKmis) {
            val dst = module(kmi)
            dst.parentFile?.mkdirs()
            context.assets.open("modules/$kmi/kexec-into-auxos.ko").use { input ->
                dst.outputStream().use { input.copyTo(it) }
            }
        }
        prefs.builtinUnpacked = version
        true
    }

    private fun kindDir(kind: ImageKind) = File(files, "images/${kind.dir}").apply { mkdirs() }

    fun list(kind: ImageKind): List<StoredImage> =
        kindDir(kind).listFiles().orEmpty().filter { it.isFile }.sortedBy { it.name }
            .map { StoredImage(kind, it.name, it) }

    fun find(kind: ImageKind, name: String?): File? =
        name?.let { File(kindDir(kind), it) }?.takeIf { it.isFile }

    fun delete(kind: ImageKind, name: String) {
        File(kindDir(kind), name).delete()
    }

    /** Copies a picked document in; gives its stored name. */
    suspend fun import(kind: ImageKind, uri: Uri): String = withContext(Dispatchers.IO) {
        val resolver = context.contentResolver
        val display = resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { c -> if (c.moveToFirst()) c.getString(0) else null }
        val name = unique(kind, safeName(display ?: kind.dir))
        val dst = File(kindDir(kind), name)
        val tmp = File(dst.parentFile, ".$name.tmp")
        val input = resolver.openInputStream(uri) ?: throw IOException("cannot open $uri")
        input.use { i -> tmp.outputStream().use { i.copyTo(it, 1 shl 20) } }
        if (!tmp.renameTo(dst)) throw IOException("cannot place $dst")
        name
    }

    /** Names reach the loader, its log and the shell: keep them plain ASCII. */
    private fun safeName(name: String): String {
        val s = name.replace(Regex("[^A-Za-z0-9._-]"), "_").trimStart('.')
        return s.ifEmpty { "image" }.take(96)
    }

    private fun unique(kind: ImageKind, name: String): String {
        val dir = kindDir(kind)
        if (!File(dir, name).exists()) return name
        val dot = name.lastIndexOf('.').takeIf { it > 0 } ?: name.length
        var i = 2
        while (true) {
            val n = name.substring(0, dot) + "-" + i + name.substring(dot)
            if (!File(dir, n).exists()) return n
            i++
        }
    }
}
