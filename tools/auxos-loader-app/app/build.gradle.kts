// SPDX-License-Identifier: GPL-2.0
import java.security.MessageDigest
import org.gradle.api.DefaultTask
import org.gradle.api.GradleException
import org.gradle.api.file.ConfigurableFileCollection
import org.gradle.api.file.DirectoryProperty
import org.gradle.api.tasks.InputFiles
import org.gradle.api.tasks.Internal
import org.gradle.api.tasks.OutputDirectory
import org.gradle.api.tasks.PathSensitive
import org.gradle.api.tasks.PathSensitivity
import org.gradle.api.tasks.TaskAction

plugins {
    alias(libs.plugins.android.application)
    // AGP 9 compiles Kotlin out of the box; only the Compose compiler plugin is applied.
    alias(libs.plugins.kotlin.compose)
}

abstract class GenerateAssetManifestTask : DefaultTask() {
    @get:InputFiles
    @get:PathSensitive(PathSensitivity.RELATIVE)
    abstract val assetFiles: ConfigurableFileCollection

    @get:Internal
    abstract val assetDirectory: DirectoryProperty

    @get:OutputDirectory
    abstract val outputDirectory: DirectoryProperty

    @TaskAction
    fun generate() {
        val root = assetDirectory.get().asFile
        fun sha256(input: java.io.InputStream): String {
            val digest = MessageDigest.getInstance("SHA-256")
            input.buffered().use { stream ->
                val buffer = ByteArray(64 * 1024)
                while (true) {
                    val count = stream.read(buffer)
                    if (count < 0) break
                    digest.update(buffer, 0, count)
                }
            }
            return digest.digest().joinToString("") { byte -> "%02x".format(byte) }
        }

        val rows = assetFiles.files.filter { it.isFile }
            .sortedBy { it.relativeTo(root).invariantSeparatorsPath }
            .map { file ->
                val hash = file.inputStream().use(::sha256)
                val path = file.relativeTo(root).invariantSeparatorsPath
                val src = if (path.startsWith("modules/")) {
                    Regex("srcversion=([A-Fa-f0-9]+)")
                        .find(String(file.readBytes(), Charsets.ISO_8859_1))?.groupValues?.get(1)
                        ?: throw GradleException("$path has no srcversion metadata")
                } else "-"
                val rowsForFile = mutableListOf("$path $hash $src")
                if (path == "builtin/kernel.zst") {
                    val process = ProcessBuilder("zstd", "-q", "-d", "-c", file.absolutePath).start()
                    val decodedHash = process.inputStream.use(::sha256)
                    if (process.waitFor() != 0) throw GradleException("zstd could not unpack $path")
                    rowsForFile += "builtin/kernel $decodedHash -"
                }
                rowsForFile
            }
        val output = outputDirectory.get().asFile
        output.mkdirs()
        File(output, "asset-manifest.txt")
            .writeText(rows.flatten().joinToString("\n", postfix = if (rows.isEmpty()) "" else "\n"))
    }
}

val prebuiltAssetDirectory = rootProject.layout.projectDirectory.dir("prebuilt/assets")
val generateAssetManifest = tasks.register<GenerateAssetManifestTask>("generateAssetManifest") {
    assetFiles.from(fileTree(prebuiltAssetDirectory))
    assetDirectory.set(prebuiltAssetDirectory)
    outputDirectory.set(layout.buildDirectory.dir("generated/asset-manifest"))
}

androidComponents {
    onVariants(selector().all()) { variant ->
        variant.sources.assets?.addGeneratedSourceDirectory(
            generateAssetManifest,
            GenerateAssetManifestTask::outputDirectory,
        )
    }
}

/*
 * YYYY.MM.DD.r<12-char SHA> of the commit being built, by its commit date so
 * a rebuild of one commit keeps its version; null without git or a checkout.
 */
fun gitVersion(): String? = try {
    val git = providers.exec {
        workingDir = rootDir
        commandLine("git", "log", "-1", "--date=format:%Y.%m.%d", "--format=%cd %H")
        isIgnoreExitValue = true
    }
    val fields = git.standardOutput.asText.get().trim().split(" ")
    if (git.result.get().exitValue == 0 && fields.size == 2 && fields[1].length >= 12)
        "${fields[0]}.r${fields[1].take(12)}"
    else
        null
} catch (e: Exception) {
    null
}

// git first, then the AKL_VERSION Gradle property or environment variable, then the default.
val aklVersion: String = gitVersion()
    ?: providers.gradleProperty("AKL_VERSION").orNull
    ?: providers.environmentVariable("AKL_VERSION").orNull
    ?: "0.1.0-dev"

android {
    namespace = "cn.classfun.auxos.launcher"
    compileSdk {
        version = release(37) {
        }
    }
    ndkVersion = "29.0.14206865"

    defaultConfig {
        applicationId = "cn.classfun.auxos.launcher"
        // GKI kernels, which the kexec module targets, start with Android 12.
        minSdk = 31
        targetSdk = 37
        versionCode = 1
        versionName = aklVersion

        ndk {
            abiFilters += listOf("arm64-v8a")
        }
        externalNativeBuild {
            cmake {
                arguments += "-DAKL_VERSION=${versionName}"
                arguments += "-DAKL_JNI=ON"
                arguments += "-DAKL_CLI=ON"
            }
        }
    }

    externalNativeBuild {
        cmake {
            // libauxkexec-load.so, libauxkexec-load.jni.so and the auxkexec-load CLI
            path = file("../native/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlin {
        compilerOptions {
            jvmTarget = org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17
        }
    }
    buildFeatures {
        aidl = true
        buildConfig = true
        compose = true
    }
    sourceSets {
        getByName("main") {
            // The built-in AuxOS (zstd-compressed) and the kexec modules per GKI
            // generation are build inputs kept out of git: see prebuilt/README.md.
            assets.srcDir(rootProject.file("prebuilt/assets"))
        }
    }
    packaging {
        jniLibs {
            // Extracted to nativeLibraryDir, so the root service process loads
            // libauxkexec-load.jni.so from a real path.
            useLegacyPackaging = true
        }
    }
    androidResources {
        // already zstd-compressed: storing them deflated again gains nothing
        noCompress += listOf("zst", "ko")
    }
}

dependencies {
    implementation(platform(libs.compose.bom))
    implementation(libs.compose.ui)
    implementation(libs.compose.foundation)
    implementation(libs.compose.material3)
    implementation(libs.compose.ui.tooling.preview)
    debugImplementation(libs.compose.ui.tooling)
    implementation(libs.activity.compose)
    implementation(libs.core.ktx)
    implementation(libs.lifecycle.viewmodel.compose)
    implementation(libs.lifecycle.runtime.compose)
    implementation(libs.libsu.core)
    implementation(libs.libsu.service)
    implementation(libs.zstd) { artifact { type = "aar" } }
    testImplementation(libs.junit)
}
