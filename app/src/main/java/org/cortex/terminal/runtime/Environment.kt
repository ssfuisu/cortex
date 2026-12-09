package org.cortex.terminal.runtime

import android.content.Context
import java.io.File

object Environment {
    fun getCortexRoot(context: Context): File {
        return File(context.filesDir, "cortex")
    }

    fun getHomeDir(context: Context): File {
        return File(getCortexRoot(context), "home")
    }

    fun getUsrDir(context: Context): File {
        return File(getCortexRoot(context), "usr")
    }

    fun getTmpDir(context: Context): File {
        return File(getCortexRoot(context), "tmp")
    }

    fun getNativeLibDir(context: Context): File {
        return File(context.applicationInfo.nativeLibraryDir)
    }

    fun buildEnvironment(context: Context): Array<String> {
        val root = getCortexRoot(context).absolutePath
        val home = getHomeDir(context).absolutePath
        val tmp = getTmpDir(context).absolutePath

        val pathList = listOf(
            "/home/.local/bin",
            "$home/.local/bin",
            "$root/usr/local/bin",
            "$root/bin",
            "$root/usr/bin",
            "$root/usr/local/sbin",
            "$root/usr/sbin",
            "$root/sbin",
            "/system/bin",
            "/system/xbin"
        )
        val pathStr = pathList.joinToString(":")

        val ldPathStr = LibraryPath.forRoot(root)

        val glibcHooks = listOf(
            File(root, "usr/lib/libcortex-hook.so"),
            File(root, "lib/libcortex-hook.so")
        )
        var hookLib = glibcHooks.firstOrNull { it.exists() }
        if (hookLib == null) {
            BootstrapManager.ensureHookLibrary(context, File(root))
            hookLib = glibcHooks.firstOrNull { it.exists() }
        }
        val preloadStr = hookLib?.absolutePath ?: ""

        val tz = try {
            java.util.TimeZone.getDefault()
        } catch (e: Exception) {
            null
        }
        val tzId = try { tz?.id ?: "UTC" } catch (e: Exception) { "UTC" }
        val now = System.currentTimeMillis()
        val offsetMillis = tz?.getOffset(now) ?: 0
        val totalMinutes = offsetMillis / 60000
        val posixSign = if (totalMinutes >= 0) "-" else "+"
        val absMinutes = Math.abs(totalMinutes)
        val hours = (absMinutes / 60).toInt()
        val mins = (absMinutes % 60).toInt()
        val shortName = try {
            val name = tz?.getDisplayName(tz.inDaylightTime(java.util.Date(now)), java.util.TimeZone.SHORT, java.util.Locale.US)
            if (!name.isNullOrEmpty() && name.all { it.isLetter() }) name else "GMT"
        } catch (e: Exception) {
            "GMT"
        }
        val stdName = when {
            shortName.length >= 3 && shortName.all { it.isLetter() } -> shortName
            totalMinutes >= 0 -> "<+%02d>".format(hours)
            else -> "<-%02d>".format(hours)
        }
        val posixTz = if (mins != 0) {
            "%s%s%d:%02d".format(stdName, posixSign, hours, mins)
        } else {
            "%s%s%d".format(stdName, posixSign, hours)
        }
        val effectiveTz = if (File(root, "usr/share/zoneinfo/$tzId").exists()) tzId else posixTz

        val certFile = File(root, "etc/ssl/certs/ca-certificates.crt").absolutePath
        val certDir = "${File(root, "etc/ssl/certs").absolutePath}:/system/etc/security/cacerts"

        val terminfo = "$root/usr/share/terminfo"
        val terminfoDirs = "$root/usr/share/terminfo:$root/lib/terminfo:$root/etc/terminfo:/usr/share/terminfo"

        val envList = mutableListOf(
            "TERM=xterm-256color",
            "COLORTERM=truecolor",
            "HOME=$home",
            "CORTEX_ROOT=$root",
            "TMPDIR=$tmp",
            "PATH=$pathStr",
            "LD_LIBRARY_PATH=$ldPathStr",
            "GLIBC_TUNABLES=glibc.pthread.rseq=0",
            "LANG=C.UTF-8",
            "LC_ALL=C.UTF-8",
            "LOCPATH=$root/usr/lib/locale",
            "USER=cortex",
            "LOGNAME=cortex",
            // Default normal Ubuntu user `cortex` (uid=1000, gid=1000, member of group sudo=27).
            "CORTEX_IDS=1000,1000,1000:1000,1000,1000:1000,27",
            // Stock Ubuntu exports SHELL at login; installers (nvm, bun, pnpm, rustup, opencode, ...)
            // read it to decide which rc file to append their PATH setup to.
            "SHELL=/bin/bash",
            "HOSTNAME=localhost",
            "PS1=${ShellProfile.PROMPT}",
            "ENV=$home/.profile",
            "DPKG_DEB_THREADS_MAX=1",
            "XZ_OPT=-T1",
            "XZ_DEFAULTS=-T1",
            "DEBIAN_FRONTEND=noninteractive",
            "DEBCONF_FRONTEND=noninteractive",
            "DEBCONF_NONINTERACTIVE_SEEN=true",
            "SSL_CERT_FILE=$certFile",
            "SSL_CERT_DIR=$certDir",
            "CURL_CA_BUNDLE=$certFile",
            "NODE_EXTRA_CA_CERTS=$certFile",
            "REQUESTS_CA_BUNDLE=$certFile",
            "TZDIR=$root/usr/share/zoneinfo",
            "TZ=$effectiveTz",
            "TERMINFO=$terminfo",
            "TERMINFO_DIRS=$terminfoDirs",
            "GODEBUG=netdns=cgo",
            // glibc's character set converters, for the architecture of the app (and so of the
            // rootfs). The hook sets this same value in every program started without it
            // (hook/setup.c), which was one setenv() and a new environment block at each start.
            "GCONV_PATH=$root/usr/lib/${gconvTriplet()}/gconv",
            "BROWSER=/usr/local/bin/xdg-open"
        )

        val execRunner = File(getNativeLibDir(context), "libcortex-exec.so")
        if (execRunner.isFile) {
            envList.add("CORTEX_EXEC_RUNNER=${execRunner.absolutePath}")
        }

        if (preloadStr.isNotEmpty()) {
            envList.add("LD_PRELOAD=$preloadStr")
        }

        return envList.toTypedArray()
    }

    /** The multiarch directory name of the rootfs: the app's own architecture is the rootfs's. */
    internal fun gconvTriplet(is64Bit: Boolean = android.os.Process.is64Bit()): String =
        if (is64Bit) "aarch64-linux-gnu" else "arm-linux-gnueabihf"
}
