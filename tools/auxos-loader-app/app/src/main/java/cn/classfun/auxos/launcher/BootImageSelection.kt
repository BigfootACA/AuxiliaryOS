// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher

import cn.classfun.auxos.launcher.data.ImageKind
import java.io.File

internal sealed class BootImageSelection {
    data class Ready(val kernel: File, val initramfs: File?) : BootImageSelection()
    data class Missing(val message: String) : BootImageSelection()
}

internal fun selectBootImages(
    kernelName: String?,
    initramfsName: String?,
    builtinKernel: File,
    find: (ImageKind, String) -> File?,
): BootImageSelection {
    val kernel = if (kernelName == null) {
        builtinKernel
    } else {
        find(ImageKind.Kernel, kernelName) ?: return BootImageSelection.Missing("找不到内核镜像")
    }
    val initramfs = if (initramfsName == null) {
        null
    } else {
        find(ImageKind.Initramfs, initramfsName) ?: return BootImageSelection.Missing("找不到 initramfs 镜像")
    }
    return BootImageSelection.Ready(kernel, initramfs)
}
