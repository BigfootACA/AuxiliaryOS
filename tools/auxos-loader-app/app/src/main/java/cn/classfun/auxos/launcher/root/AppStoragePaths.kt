// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.root

import java.io.File

/** Resolve an absolute app path and require it to stay inside one allowed subtree. */
internal fun insideAppStorage(base: File, path: String, vararg dirs: String): String {
    val input = File(path)
    if (!input.isAbsolute) throw SecurityException("$path is not an absolute path")
    val file = input.canonicalFile
    for (dir in dirs) {
        val root = File(base, dir).canonicalFile
        if (file.path.startsWith(root.path + File.separator)) return file.path
    }
    throw SecurityException("$path is outside the app's ${dirs.joinToString()} storage")
}
