// SPDX-License-Identifier: GPL-2.0
package cn.classfun.auxos.launcher.root

import java.io.File
import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

class AppStoragePathsTest {
    @Test
    fun acceptsCanonicalPathsUnderAnAllowedDirectory() {
        val base = Files.createTempDirectory("app-paths-").toFile()
        try {
            val image = File(base, "images/kernel").apply {
                parentFile?.mkdirs()
                writeText("kernel")
            }
            assertEquals(image.canonicalPath, insideAppStorage(base, image.absolutePath, "images"))
        } finally {
            base.deleteRecursively()
        }
    }

    @Test
    fun rejectsDotDotThatEscapesTheAllowedDirectory() {
        val base = Files.createTempDirectory("app-paths-").toFile()
        try {
            val outside = File(base, "outside").apply { mkdirs() }
            val escaped = File(base, "images/../outside/kernel").absolutePath
            outside.mkdirs()
            assertThrows(SecurityException::class.java) {
                insideAppStorage(base, escaped, "images")
            }
        } finally {
            base.deleteRecursively()
        }
    }

    @Test
    fun rejectsSymlinksThatResolveOutsideTheAllowedDirectory() {
        val base = Files.createTempDirectory("app-paths-").toFile()
        val outside = Files.createTempDirectory("app-outside-").toFile()
        try {
            val images = File(base, "images").apply { mkdirs() }
            val target = File(outside, "kernel").apply { writeText("kernel") }
            val link = File(images, "kernel")
            Files.createSymbolicLink(link.toPath(), target.toPath())
            assertThrows(SecurityException::class.java) {
                insideAppStorage(base, link.absolutePath, "images")
            }
        } finally {
            base.deleteRecursively()
            outside.deleteRecursively()
        }
    }
}
