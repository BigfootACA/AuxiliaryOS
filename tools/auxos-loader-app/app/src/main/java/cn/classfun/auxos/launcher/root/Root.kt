// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.root

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.IBinder
import com.topjohnwu.superuser.Shell
import com.topjohnwu.superuser.ipc.RootService
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withContext
import kotlin.coroutines.resume

/** Root through libsu: the shell for commands, the service for the loader. */
object Root {
    /** Asks the root manager (KernelSU, Magisk...) once; true when granted. */
    suspend fun request(): Boolean = withContext(Dispatchers.IO) {
        suspendCancellableCoroutine { cont ->
            Shell.getShell { shell -> if (cont.isActive) cont.resume(shell.isRoot) }
        }
    }

    /** Granted earlier, without asking again (null: not known yet). */
    fun granted(): Boolean? = Shell.isAppGrantedRoot()

    data class Result(val ok: Boolean, val out: List<String>, val err: List<String>)

    suspend fun sh(vararg cmds: String): Result = withContext(Dispatchers.IO) {
        val out = ArrayList<String>()
        val err = ArrayList<String>()
        val r = Shell.cmd(*cmds).to(out, err).exec()
        Result(r.isSuccess, out, err)
    }

    /** Binds [LoaderService]; the connection stays until [unbind]. */
    suspend fun bindLoader(context: Context): Pair<ILoader, ServiceConnection> =
        withContext(Dispatchers.Main) {
            suspendCancellableCoroutine { cont ->
                val conn = object : ServiceConnection {
                    override fun onServiceConnected(name: ComponentName?, service: IBinder) {
                        if (cont.isActive) cont.resume(ILoader.Stub.asInterface(service) to this)
                    }

                    override fun onServiceDisconnected(name: ComponentName?) {}
                }
                RootService.bind(Intent(context, LoaderService::class.java), conn)
                cont.invokeOnCancellation { RootService.unbind(conn) }
            }
        }

    suspend fun unbind(conn: ServiceConnection) = withContext(Dispatchers.Main) {
        RootService.unbind(conn)
    }
}
