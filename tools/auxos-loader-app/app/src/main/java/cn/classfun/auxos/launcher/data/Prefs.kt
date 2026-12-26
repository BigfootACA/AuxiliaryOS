// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.data

import android.content.Context
import androidx.core.content.edit

/** What the user chose, kept between runs. */
class Prefs(context: Context) {
    private val sp = context.getSharedPreferences("launcher", Context.MODE_PRIVATE)

    companion object {
        /** The default AuxOS command line; the loader appends the bootloader's keys. */
        const val DEFAULT_CMDLINE =
            "loglevel=6 panic=30 qcom_scm.download_mode=mini " +
                "usb_gadget_functions=adb qcom_ufs.readonly=1 display_no_firmware_fb"

        /** The default of older versions: kept unchanged, it follows the new one. */
        private const val OLD_DEFAULT_CMDLINE =
            "loglevel=6 panic=0 bootlogo=0 qcom_scm.download_mode=mini " +
                "usb_gadget_functions=adb qcom_ufs.readonly=1 display_no_firmware_fb"
    }

    /** null: the built-in AuxOS; else an imported kernel's file name. */
    var kernel: String?
        get() = sp.getString("kernel", null)
        set(v) = sp.edit { putString("kernel", v) }

    /** null: none (the default). */
    var initramfs: String?
        get() = sp.getString("initramfs", null)
        set(v) = sp.edit { putString("initramfs", v) }

    /** hand Android's authorized adb hosts over to AuxOS (the default) */
    var adbKeys: Boolean
        get() = sp.getBoolean("adb_keys", true)
        set(v) = sp.edit { putBoolean("adb_keys", v) }

    var keepDisplay: Boolean
        get() = sp.getBoolean("keep_display", true)
        set(v) = sp.edit { putBoolean("keep_display", v) }

    var cmdline: String
        get() = sp.getString("cmdline", null)?.takeIf { it != OLD_DEFAULT_CMDLINE } ?: DEFAULT_CMDLINE
        set(v) = sp.edit { putString("cmdline", v) }

    /** The built-in AuxOS version last unpacked (see ImageStore). */
    var builtinUnpacked: String?
        get() = sp.getString("builtin_unpacked", null)
        set(v) = sp.edit { putString("builtin_unpacked", v) }

    fun setImportedDigest(path: String, digest: String) = sp.edit { putString("asset_digest:$path", digest) }

    fun importedDigest(path: String): String? = sp.getString("asset_digest:$path", null)
}
