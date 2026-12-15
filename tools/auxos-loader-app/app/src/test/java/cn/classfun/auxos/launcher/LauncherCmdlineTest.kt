// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher

import cn.classfun.auxos.launcher.ui.CMDLINE_PRESETS
import cn.classfun.auxos.launcher.ui.toggleParam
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
            assertNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 loglevel=$level"))
        assertNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 console=tty0 loglevel=6 panic=0"))
    }

    @Test
    fun loglevelAboveSixIsRejected() {
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 loglevel=7"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 console=tty0 loglevel=8"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 debug"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 verbose=1"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 debug="))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 verbose="))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 nodebug"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 noverbose"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 nodebug=1"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 noverbose=0"))
        for (tok in listOf("Nodebug", "nOdebug", "NOdebug", "Noverbose", "nOverbose", "NOverbose", "NOdebug=1", "NOverbose=0"))
            assertNotNull("must reject $tok", LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 $tok"))
    }

    @Test
    fun invalidLoglevelIsRejected() {
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 loglevel=-1"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 loglevel=abc"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 loglevel="))
    }

    @Test
    fun presetsStayWithinLogLevelSix() {
        assertEquals("loglevel=6", CMDLINE_PRESETS.first())
        assertTrue("loglevel=6" in CMDLINE_PRESETS)
        assertFalse("loglevel=7" in CMDLINE_PRESETS)
        assertNull(LauncherViewModel.cmdlineError(CMDLINE_PRESETS.joinToString(" ")))
    }

    @Test
    fun readonlyParameterIsRequiredAndCannotBeToggledOff() {
        assertNotNull(LauncherViewModel.cmdlineError("loglevel=6"))
        assertNotNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=0"))
        assertNull(LauncherViewModel.cmdlineError("qcom_ufs.readonly=1 loglevel=6"))
        assertEquals(
            "qcom_ufs.readonly=1 loglevel=6",
            toggleParam("qcom_ufs.readonly=1 loglevel=6", "qcom_ufs.readonly=1"),
        )
        assertEquals(
            "loglevel=6 qcom_ufs.readonly=1",
            toggleParam("loglevel=6 qcom_ufs.readonly=0", "qcom_ufs.readonly=1"),
        )
    }
}
