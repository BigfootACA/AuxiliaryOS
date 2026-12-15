// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.kexec

/**
 * libauxkexec-load through libauxkexec-load.jni.so. Only the root service
 * calls it: the loader reads root-only files and talks to the module over netlink.
 * Results are the command line's exit codes ([OK], [FAIL], [USAGE]).
 */
object NativeLoader {
    const val OK = 0
    const val FAIL = 1
    const val USAGE = 2

    const val INFO = 0
    const val ERROR = 1

    /** One message, without a trailing newline. */
    fun interface Log {
        fun line(level: Int, msg: String)
    }

    init {
        System.loadLibrary("auxkexec-load.jni")
    }

    @JvmStatic
    external fun load(
        image: String,
        imageSha256: String?,
        initramfs: String?,
        initramfsSha256: String?,
        adbKeys: String?,
        cmdline: String,
        outTree: String?,
        autoPlace: Boolean,
        imageAddr: Long,
        fullMem: Boolean,
        ramMb: Long,
        fileOwner: Int,
        dryRun: Boolean,
        log: Log?,
    ): Int

    @JvmStatic
    external fun disarm(log: Log?): Int

    @JvmStatic
    external fun insmod(module: String, params: String, expectedSha256: String?, fileOwner: Int, log: Log?): Int

    @JvmStatic
    external fun version(): String
}
