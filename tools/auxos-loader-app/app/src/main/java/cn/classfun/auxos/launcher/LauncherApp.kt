// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher

import android.app.Application
import com.topjohnwu.superuser.Shell

class LauncherApp : Application() {
    companion object {
        init {
            // one root shell for the whole app, in the global mount namespace
            Shell.enableVerboseLogging = BuildConfig.DEBUG
            Shell.setDefaultBuilder(
                Shell.Builder.create()
                    .setFlags(Shell.FLAG_MOUNT_MASTER)
                    .setTimeout(15)
            )
        }
    }
}
