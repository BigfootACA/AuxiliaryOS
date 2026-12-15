#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Compile BootRunner.kt against fake Android, root and coroutine stubs and
# check that a failed jump disarms the armed module.
#   tests/bootrunner-disarm-test.sh [BOOTRUNNER.kt]
# Needs java and a Kotlin compiler (kotlinc, or KOTLIN_LIB / a Gradle install).
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
runner=${1:-$here/app/src/main/java/cn/classfun/auxos/launcher/kexec/BootRunner.kt}
workbase=${BOOTRUNNER_TEST_WORK:-${TMPDIR:-$PWD}}
work=$(mktemp -d "$workbase/.bootrunner-disarm.XXXXXX")
trap 'rm -rf "$work"' EXIT

compiler_lib=${KOTLIN_LIB:-}
if [ -z "$compiler_lib" ]; then
	for candidate in "${GRADLE_HOME:+$GRADLE_HOME/lib}" "${GRADLE_USER_HOME:+$GRADLE_USER_HOME}" "$HOME/.gradle"; do
		[ -n "$candidate" ] || continue
		if ls "$candidate"/kotlin-compiler-embeddable-*.jar >/dev/null 2>&1; then
			compiler_lib=$candidate
			break
		fi
		if [ -d "$candidate/wrapper/dists" ]; then
			dir=$(find "$candidate/wrapper/dists" -type d -name lib -path '*/gradle-*' 2>/dev/null |
				while IFS= read -r d; do
					if ls "$d"/kotlin-compiler-embeddable-*.jar >/dev/null 2>&1; then
						printf '%s\n' "$d"
						break
					fi
				done)
			if [ -n "$dir" ]; then
				compiler_lib=$dir
				break
			fi
		fi
	done
fi

if [ -n "$compiler_lib" ] &&
   ls "$compiler_lib"/kotlin-compiler-embeddable-*.jar >/dev/null 2>&1 &&
   ls "$compiler_lib"/kotlin-stdlib-*.jar >/dev/null 2>&1; then
	cp=
	for jar in "$compiler_lib"/kotlin-compiler-embeddable-*.jar \
		"$compiler_lib"/kotlin-stdlib-*.jar \
		"$compiler_lib"/kotlin-script-runtime-*.jar \
		"$compiler_lib"/kotlin-reflect-*.jar \
		"$compiler_lib"/kotlin-daemon-embeddable-*.jar \
		"$compiler_lib"/kotlinx-coroutines-core-jvm-*.jar \
		"$compiler_lib"/annotations-*.jar; do
		[ -f "$jar" ] || continue
		cp=${cp:+$cp:}$jar
	done
	stdlib=$(ls "$compiler_lib"/kotlin-stdlib-*.jar | head -n 1)
	compile() {
		java -Djava.io.tmpdir="$work" -cp "$cp" org.jetbrains.kotlin.cli.jvm.K2JVMCompiler \
			-no-stdlib -no-reflect -jvm-target 17 -classpath "$stdlib" \
			-d "$work/bootrunner-test.jar" "$@" >/dev/null
	}
elif command -v kotlinc >/dev/null 2>&1; then
	stdlib=$(dirname "$(readlink -f "$(command -v kotlinc)")")/../lib/kotlin-stdlib.jar
	compile() {
		kotlinc -jvm-target 17 -d "$work/bootrunner-test.jar" "$@" >/dev/null
	}
else
	echo "bootrunner-disarm-test: no Kotlin compiler; set KOTLIN_LIB or install kotlinc" >&2
	exit 2
fi

cat > "$work/AndroidStubs.kt" <<'EOF'
package android.content

open class Context
interface ServiceConnection
EOF

cat > "$work/AppStubs.kt" <<'EOF'
package cn.classfun.auxos.launcher.data

data class DeviceInfo(val kernelRelease: String, val kmi: String?)
EOF

cat > "$work/RootStubs.kt" <<'EOF'
package cn.classfun.auxos.launcher.root

import android.content.Context
import android.content.ServiceConnection

const val ANDROID_ADB_KEYS = "/data/misc/adb/adb_keys"

interface ILogSink {
    fun line(level: Int, msg: String)
    abstract class Stub : ILogSink
}

interface ILoader {
    fun version(): String
    fun insmod(module: String, params: String?, sink: ILogSink?): Int
    fun load(
        image: String,
        imageSha256: String?,
        initramfs: String?,
        initramfsSha256: String?,
        adbKeys: String?,
        cmdline: String,
        outTree: String?,
        fullMem: Boolean,
        dryRun: Boolean,
        sink: ILogSink?,
    ): Int
    fun disarm(sink: ILogSink?): Int
}

object FakeLoader : ILoader {
    var insmodCalls = 0
    var loadCalls = 0
    var disarmCalls = 0

    fun reset() {
        insmodCalls = 0
        loadCalls = 0
        disarmCalls = 0
    }

    override fun version(): String = "test"
    override fun insmod(module: String, params: String?, sink: ILogSink?): Int {
        insmodCalls++
        Root.moduleLoaded = true
        return 0
    }
    override fun load(
        image: String,
        imageSha256: String?,
        initramfs: String?,
        initramfsSha256: String?,
        adbKeys: String?,
        cmdline: String,
        outTree: String?,
        fullMem: Boolean,
        dryRun: Boolean,
        sink: ILogSink?,
    ): Int {
        loadCalls++
        return 0
    }
    override fun disarm(sink: ILogSink?): Int {
        disarmCalls++
        return 0
    }
}

data class Result(val ok: Boolean, val out: List<String>, val err: List<String>)

object Root {
    var moduleLoaded = false
    var stateOk = false
    var stateOut: List<String> = emptyList()
    var jumpOk = false
    var jumpCalls = 0
    var rmmodCalls = 0

    fun reset() {
        moduleLoaded = false
        stateOk = false
        stateOut = emptyList()
        jumpOk = false
        jumpCalls = 0
        rmmodCalls = 0
    }

    suspend fun sh(vararg cmds: String): Result {
        val line = cmds.joinToString("; ")
        return when {
            cmds.size == 1 && cmds[0] == "id -u" -> Result(true, listOf("0"), emptyList())
            cmds.size == 1 && cmds[0] == "[ -d /sys/module/kexec_into_auxos ]" ->
                Result(moduleLoaded, emptyList(), emptyList())
            line.contains("cat /sys/module/kexec_into_auxos/parameters") ->
                if (moduleLoaded && stateOk) Result(true, stateOut, emptyList())
                else Result(false, emptyList(), emptyList())
            cmds.size == 1 && cmds[0] == "rmmod kexec_into_auxos" -> {
                rmmodCalls++
                moduleLoaded = false
                Result(true, emptyList(), emptyList())
            }
            cmds.size == 1 && cmds[0].startsWith("svc power reboot ") -> {
                jumpCalls++
                Result(jumpOk, emptyList(), if (jumpOk) emptyList() else listOf("jump failed"))
            }
            else -> Result(true, emptyList(), emptyList())
        }
    }

    suspend fun bindLoader(context: Context): Pair<ILoader, ServiceConnection> =
        FakeLoader to object : ServiceConnection {}

    suspend fun unbind(conn: ServiceConnection) {}
}
EOF

cat > "$work/KexecStubs.kt" <<'EOF'
package cn.classfun.auxos.launcher.kexec

object NativeLoader {
    const val OK = 0
    const val FAIL = 1
    const val USAGE = 2
    const val INFO = 0
    const val ERROR = 1
}
EOF

cat > "$work/CoroutinesStubs.kt" <<'EOF'
package kotlinx.coroutines

import kotlin.coroutines.CoroutineContext
import kotlin.coroutines.EmptyCoroutineContext

open class CoroutineDispatcher : CoroutineContext.Element {
    override val key: CoroutineContext.Key<*> get() = CoroutineDispatcher
    companion object : CoroutineContext.Key<CoroutineDispatcher>
}

object Dispatchers {
    val IO: CoroutineDispatcher = CoroutineDispatcher()
    val Main: CoroutineDispatcher = CoroutineDispatcher()
}

object NonCancellable : CoroutineContext.Element {
    private object Key : CoroutineContext.Key<NonCancellable>
    override val key: CoroutineContext.Key<*> get() = Key
}

suspend fun currentCoroutineContext(): CoroutineContext = EmptyCoroutineContext

suspend fun <T> withContext(context: CoroutineContext, block: suspend () -> T): T = block()

fun CoroutineContext.ensureActive() {}
EOF

cat > "$work/TestMain.kt" <<'EOF'
import android.content.Context
import cn.classfun.auxos.launcher.data.DeviceInfo
import cn.classfun.auxos.launcher.kexec.BootRunner
import cn.classfun.auxos.launcher.root.FakeLoader
import cn.classfun.auxos.launcher.root.Root
import java.io.File
import java.lang.reflect.Proxy
import kotlin.coroutines.Continuation
import kotlin.coroutines.CoroutineContext
import kotlin.coroutines.EmptyCoroutineContext
import kotlin.coroutines.startCoroutine
import kotlin.system.exitProcess

private fun runSuspend(block: suspend () -> Unit) {
    var done: Result<Unit>? = null
    block.startCoroutine(object : Continuation<Unit> {
        override val context: CoroutineContext = EmptyCoroutineContext
        override fun resumeWith(result: Result<Unit>) {
            done = result
        }
    })
    checkNotNull(done) { "the test coroutine did not run synchronously" }.getOrThrow()
}

fun main() {
    val dir = File(System.getProperty("java.io.tmpdir"), "bootrunner-disarm-${System.nanoTime()}")
    check(dir.mkdirs()) { "cannot create $dir" }
    try {
        val kernel = File(dir, "Image").apply { writeText("kernel") }
        val module = File(dir, "kexec_into_auxos.ko").apply { writeText("module") }
        Root.reset()
        FakeLoader.reset()

        val listener = Proxy.newProxyInstance(
            BootRunner.Listener::class.java.classLoader,
            arrayOf(BootRunner.Listener::class.java),
        ) { _, method, _ ->
            when (method.name) {
                "toString" -> "FakeListener"
                "hashCode" -> 0
                "equals" -> false
                else -> Unit
            }
        } as BootRunner.Listener
        val plan = BootRunner.Plan(
            kernel = kernel,
            initramfs = null,
            adbKeys = false,
            cmdline = "qcom_ufs.readonly=1 loglevel=6",
            fullMem = true,
            keepDisplay = true,
            device = DeviceInfo("6.6.127-android15-8", "android15-6.6"),
            module = module,
            moduleSrcversion = "test-srcversion",
            kernelSha256 = "0000000000000000000000000000000000000000000000000000000000000000",
            initramfsSha256 = null,
            outTree = null,
        )

        var failure: Throwable? = null
        try {
            runSuspend { BootRunner(Context()).run(plan, listener) { true } }
        } catch (error: Throwable) {
            failure = error
        }
        if (failure == null) {
            System.err.println("FAIL: BootRunner did not report the failed jump")
            exitProcess(1)
        }
        if (FakeLoader.insmodCalls != 1 || FakeLoader.loadCalls != 1 || Root.jumpCalls != 1) {
            System.err.println(
                "FAIL: boot steps did not run (insmod=${FakeLoader.insmodCalls} " +
                    "load=${FakeLoader.loadCalls} jump=${Root.jumpCalls})",
            )
            exitProcess(1)
        }
        if (FakeLoader.disarmCalls < 1) {
            System.err.println("FAIL: module was not disarmed after a failed jump (disarm=${FakeLoader.disarmCalls})")
            exitProcess(1)
        }

        // Case 2: already-loaded legacy module without /sys/module/.../srcversion must disarm + rmmod + insmod.
        Root.reset()
        FakeLoader.reset()
        Root.moduleLoaded = true
        Root.stateOk = false
        Root.jumpOk = true
        runSuspend { BootRunner(Context()).run(plan, listener) { true } }
        if (FakeLoader.disarmCalls < 1 || Root.rmmodCalls != 1 || FakeLoader.insmodCalls != 1) {
            System.err.println(
                "FAIL: legacy loaded module was not reloaded " +
                    "(disarm=${FakeLoader.disarmCalls} rmmod=${Root.rmmodCalls} insmod=${FakeLoader.insmodCalls})",
            )
            exitProcess(1)
        }

        // Case 3: already-loaded module matching params and srcversion is reused without reload.
        Root.reset()
        FakeLoader.reset()
        Root.moduleLoaded = true
        Root.stateOk = true
        Root.stateOut = listOf("qcom_scm,msm_drm", "kexec-into-auxos", "test-srcversion")
        Root.jumpOk = true
        runSuspend { BootRunner(Context()).run(plan, listener) { true } }
        if (Root.rmmodCalls != 0 || FakeLoader.insmodCalls != 0) {
            System.err.println(
                "FAIL: matching loaded module was unnecessarily reloaded " +
                    "(disarm=${FakeLoader.disarmCalls} rmmod=${Root.rmmodCalls} insmod=${FakeLoader.insmodCalls})",
            )
            exitProcess(1)
        }

        // Case 4: already-loaded module with stale srcversion is disarmed, removed and reloaded.
        Root.reset()
        FakeLoader.reset()
        Root.moduleLoaded = true
        Root.stateOk = true
        Root.stateOut = listOf("qcom_scm,msm_drm", "kexec-into-auxos", "stale-srcversion")
        Root.jumpOk = true
        runSuspend { BootRunner(Context()).run(plan, listener) { true } }
        if (FakeLoader.disarmCalls < 1 || Root.rmmodCalls != 1 || FakeLoader.insmodCalls != 1) {
            System.err.println(
                "FAIL: stale srcversion module was not reloaded " +
                    "(disarm=${FakeLoader.disarmCalls} rmmod=${Root.rmmodCalls} insmod=${FakeLoader.insmodCalls})",
            )
            exitProcess(1)
        }

        println("PASS: BootRunner disarm and module srcversion reload checks passed")
    } finally {
        dir.deleteRecursively()
    }
}
EOF

compile "$runner" "$work/AndroidStubs.kt" "$work/AppStubs.kt" "$work/RootStubs.kt" \
	"$work/KexecStubs.kt" "$work/CoroutinesStubs.kt" "$work/TestMain.kt"
java -Djava.io.tmpdir="$work" -cp "$work/bootrunner-test.jar:$stdlib" TestMainKt
