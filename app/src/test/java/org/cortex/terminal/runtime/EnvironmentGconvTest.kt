package org.cortex.terminal.runtime

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class EnvironmentGconvTest {

    @Test
    fun tripletFollowsTheAppsArchitecture() {
        assertEquals("aarch64-linux-gnu", Environment.gconvTriplet(true))
        assertEquals("arm-linux-gnueabihf", Environment.gconvTriplet(false))
    }

    // The session's GCONV_PATH must be the value the hook would set (hook/setup.c), or the hook
    // replaces it in every program and nothing is saved
    @Test
    fun hookSetsTheSameDirectories() {
        var dir: File? = File(System.getProperty("user.dir") ?: ".")
        var setup: File? = null
        while (dir != null && setup == null) {
            setup = listOf(
                File(dir, "app/src/main/cpp/hook/setup.c"),
                File(dir, "src/main/cpp/hook/setup.c")
            ).firstOrNull { it.isFile }
            dir = dir.parentFile
        }
        val source = setup?.readText() ?: error("hook/setup.c not found")
        for (is64 in listOf(true, false)) {
            val rel = "\"/usr/lib/${Environment.gconvTriplet(is64)}/gconv\""
            assertTrue("hook/setup.c has no $rel", source.contains(rel))
        }
    }
}
