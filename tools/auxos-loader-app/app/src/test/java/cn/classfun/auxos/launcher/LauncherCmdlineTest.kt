// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher

import cn.classfun.auxos.launcher.ui.CMDLINE_PRESETS
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class LauncherCmdlineTest {
    @Test
    fun loglevelUpToSixIsAccepted() {
        for (level in 0..6)
            assertNull(LauncherViewModel.cmdlineError("loglevel=$level"))
        assertNull(LauncherViewModel.cmdlineError("console=tty0 loglevel=6 panic=0"))
    }

    @Test
    fun loglevelAboveSixIsRejected() {
        assertNotNull(LauncherViewModel.cmdlineError("loglevel=7"))
        assertNotNull(LauncherViewModel.cmdlineError("console=tty0 loglevel=8"))
    }

    @Test
    fun invalidLoglevelIsRejected() {
        assertNotNull(LauncherViewModel.cmdlineError("loglevel=-1"))
        assertNotNull(LauncherViewModel.cmdlineError("loglevel=abc"))
        assertNotNull(LauncherViewModel.cmdlineError("loglevel="))
    }

    @Test
    fun presetsStayWithinLogLevelSix() {
        assertEquals("loglevel=6", CMDLINE_PRESETS.first())
        assertTrue("loglevel=6" in CMDLINE_PRESETS)
        assertFalse("loglevel=7" in CMDLINE_PRESETS)
        assertNull(LauncherViewModel.cmdlineError(CMDLINE_PRESETS.joinToString(" ")))
    }
}
