// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher

import cn.classfun.auxos.launcher.data.ImageKind
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class BootImageSelectionTest {
    @Test
    fun missingSelectedInitramfsIsReported() {
        val kernel = File("/images/kernel")
        val selection = selectBootImages("kernel", "initramfs", File("/builtin/kernel")) { kind, name ->
            if (kind == ImageKind.Kernel && name == "kernel") kernel else null
        }

        assertTrue(selection is BootImageSelection.Missing)
        assertEquals("找不到 initramfs 镜像", (selection as BootImageSelection.Missing).message)
    }

    @Test
    fun noSelectedKernelUsesTheBuiltinAndNoInitramfs() {
        val builtin = File("/builtin/kernel")
        val selection = selectBootImages(null, null, builtin) { _, _ -> null }

        assertTrue(selection is BootImageSelection.Ready)
        selection as BootImageSelection.Ready
        assertEquals(builtin, selection.kernel)
        assertNull(selection.initramfs)
    }
}
