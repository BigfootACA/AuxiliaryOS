// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.data

import android.os.Build
import android.system.Os

/** The running kernel and the GKI generation (KMI) its modules are built for. */
data class DeviceInfo(
    val model: String,
    val kernelRelease: String,
    /** like "android15-6.6"; null on a kernel that is not a GKI one */
    val kmi: String?,
) {
    /** "6.6.56-android15-8": the release up to the build's own suffix. */
    val shortRelease: String
        get() = SHORT.find(kernelRelease)?.value ?: kernelRelease

    companion object {
        private val KMI = Regex("""^(\d+)\.(\d+)[.\d]*-(android\d+)-""")
        private val SHORT = Regex("""^\d+\.\d+(\.\d+)?(-android\d+-\d+)?""")

        fun kmiOf(release: String): String? =
            KMI.find(release)?.let { m -> "${m.groupValues[3]}-${m.groupValues[1]}.${m.groupValues[2]}" }

        fun current(): DeviceInfo {
            val release = runCatching { Os.uname().release }.getOrNull()
                ?: System.getProperty("os.version").orEmpty()
            val model = listOf(Build.MANUFACTURER, Build.MODEL)
                .filter { it.isNotBlank() }
                .distinct()
                .joinToString(" ")
            return DeviceInfo(model, release, kmiOf(release))
        }
    }
}
