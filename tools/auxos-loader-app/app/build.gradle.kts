// SPDX-License-Identifier: GPL-2.0
plugins {
    alias(libs.plugins.android.application)
    // AGP 9 compiles Kotlin out of the box; only the Compose compiler plugin is applied.
    alias(libs.plugins.kotlin.compose)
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
