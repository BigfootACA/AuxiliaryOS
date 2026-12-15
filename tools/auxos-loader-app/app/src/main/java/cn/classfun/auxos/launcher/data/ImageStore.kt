// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.data

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import com.github.luben.zstd.ZstdInputStream
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.security.MessageDigest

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
    private val manifest: Map<String, AssetRecord> by lazy { readManifest() }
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

    data class AssetRecord(val sha256: String, val srcversion: String?)

    fun sha256(file: File): String? {
        val relative = file.canonicalFile.relativeToOrNull(files.canonicalFile)?.invariantSeparatorsPath
        return relative?.let { manifest[it]?.sha256 ?: prefs.importedDigest(it) }
    }

    fun assetSha256(path: String): String? = manifest[path]?.sha256
    fun moduleSrcversion(path: String): String? = manifest[path]?.srcversion

    fun verifyStored(file: File): Boolean {
        val relative = file.canonicalFile.relativeToOrNull(files.canonicalFile)?.invariantSeparatorsPath
            ?: return false
        val expected = manifest[relative]?.sha256 ?: prefs.importedDigest(relative) ?: return false
        if (!file.isFile) return false
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().buffered().use { input ->
            val buffer = ByteArray(64 * 1024)
            while (true) {
                val count = input.read(buffer)
                if (count < 0) break
                digest.update(buffer, 0, count)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it) } == expected
    }

    private fun readManifest(): Map<String, AssetRecord> = runCatching {
        context.assets.open("asset-manifest.txt").bufferedReader().useLines { lines ->
            lines.mapNotNull { line ->
                val fields = line.split(' ', limit = 3)
                if (fields.size != 3 || !fields[1].matches(Regex("[0-9a-f]{64}"))) null
                else fields[0] to AssetRecord(fields[1], fields[2].takeUnless { it == "-" })
            }.toMap()
        }
    }.getOrDefault(emptyMap())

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
        if (prefs.builtinUnpacked == version && verifyStored(builtinKernel) &&
            moduleKmis.all { verifyStored(module(it)) }
        ) return@withContext true
        builtinKernel.parentFile?.mkdirs()
        val tmp = File.createTempFile("kernel.", ".tmp", builtinKernel.parentFile)
        try {
            context.assets.open("builtin/kernel.zst").use { raw ->
                ZstdInputStream(raw.buffered()).use { zin ->
                    FileOutputStream(tmp).use { out ->
                        zin.copyTo(out, 1 shl 20)
                        out.fd.sync()
                    }
                }
            }
            if (!tmp.renameTo(builtinKernel)) throw IOException("cannot place $builtinKernel")
        } finally {
            tmp.delete()
        }
        if (!verifyStored(builtinKernel)) throw IOException("built-in kernel digest mismatch")
        for (kmi in moduleKmis) {
            val dst = module(kmi)
            dst.parentFile?.mkdirs()
            val tmpModule = File.createTempFile("module.", ".tmp", dst.parentFile)
            try {
                context.assets.open("modules/$kmi/kexec-into-auxos.ko").use { input ->
                    FileOutputStream(tmpModule).use { out ->
                        input.copyTo(out)
                        out.fd.sync()
                    }
                }
                if (!tmpModule.renameTo(dst)) throw IOException("cannot place $dst")
            } finally {
                tmpModule.delete()
            }
            if (!verifyStored(dst)) throw IOException("module digest mismatch for $kmi")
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
        val tmp = File.createTempFile("image.", ".tmp", dst.parentFile)
        try {
            val input = resolver.openInputStream(uri) ?: throw IOException("cannot open $uri")
            input.use { i ->
                FileOutputStream(tmp).use { out ->
                    i.copyTo(out, 1 shl 20)
                    out.fd.sync()
                }
            }
            if (!tmp.renameTo(dst)) throw IOException("cannot place $dst")
        } finally {
            tmp.delete()
        }
        val relative = dst.canonicalFile.relativeTo(files.canonicalFile).invariantSeparatorsPath
        val digest = MessageDigest.getInstance("SHA-256")
        dst.inputStream().buffered().use { stream ->
            val buffer = ByteArray(64 * 1024)
            while (true) {
                val count = stream.read(buffer)
                if (count < 0) break
                digest.update(buffer, 0, count)
            }
        }
        prefs.setImportedDigest(relative, digest.digest().joinToString("") { "%02x".format(it) })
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
