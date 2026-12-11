package org.cortex.terminal.runtime

import java.io.File
import java.io.InputStream
import java.io.PushbackInputStream
import java.util.zip.GZIPInputStream

/** The in-process lock for rewriting var/lib/dpkg/status; held for the moment of the write only. */
internal object DpkgStatus {
    val lock = Any()

    /** dpkg's two locks, the way dpkg takes them; null while apt or dpkg is running. */
    fun tryLock(root: File): FileLocks? = FileLocks.tryLock(
        listOf(File(root, "var/lib/dpkg/lock-frontend"), File(root, "var/lib/dpkg/lock"))
    )
}

/**
 * The C development files for the glibc that Cortex runs: libc6-dev and the four packages it needs,
 * registered in dpkg's database so that apt sees them as installed.
 *
 * Why they come with the app: the libc6 in the root file system is patched for Android's seccomp filter
 * and kept away from apt, so Ubuntu's libc6-dev (which needs exactly the installed libc6, and whose
 * name matches the libc6* pin) could never be installed, nor build-essential, g++ or any -dev package
 * behind it. The overlay is built by scripts/build-dev-overlay.py from the stock packages; the only
 * change is that the exact libc6 and libcrypt1 versions in Depends became "at least", so it also fits
 * the older libc6 of an old installation.
 *
 * Runs on a background thread, once per root file system, and does nothing when the packages are
 * there already (installed by the user, or by an earlier run).
 */
object DevPackages {
    enum class Result {
        /** The packages were unpacked and registered. */
        INSTALLED,

        /** An earlier run did this. */
        ALREADY_DONE,

        /** Some of the packages are registered already; they are left alone. */
        NOT_NEEDED,

        /** No matching libc6, no overlay in the app, or no dpkg database. */
        NOT_POSSIBLE,

        /** apt or dpkg is running; the next start tries again. */
        BUSY,

        /** Unpacking or registering failed; the next start tries again. */
        FAILED
    }

    class Outcome(val result: Result, val detail: String = "") {
        override fun toString() = "$result${if (detail.isEmpty()) "" else ": $detail"}"
    }

    val PACKAGES = listOf("libc6-dev", "libc-dev-bin", "libcrypt-dev", "linux-libc-dev", "rpcsvc-proto")

    /** The glibc series the overlay was built for. */
    const val GLIBC_SERIES = "2.43"

    /** Path of the stanzas inside the overlay, relative to the root file system. */
    const val STATUS_RESOURCE = "var/lib/cortex/devpkgs/status"
    const val DONE_MARKER = "var/lib/cortex/devpkgs/installed"

    /**
     * The overlay in the APK. The build stores the .tar.gz assets unpacked (as .tar: the APK compresses them
     * as a whole), so the plain name comes first, the way findBootstrapAsset does it.
     */
    fun assetNames(is64Bit: Boolean): List<String> = DEV.assetNames(is64Bit)

    /**
     * A set of packages that comes with the app as an overlay (see scripts/build-dev-overlay.py):
     * unpacked into the root file system and registered in dpkg's database, once.
     *
     * @param glibcSeries the glibc the set was built for, or null when any libc6 does
     */
    internal class Spec(
        val label: String,
        val packages: List<String>,
        val assetBase: String,
        val statusResource: String,
        val doneMarker: String,
        val glibcSeries: String?
    ) {
        /** The overlay in the APK, unpacked (.tar, as the build stores it) or not. */
        fun assetNames(is64Bit: Boolean): List<String> {
            val base = "$assetBase-${if (is64Bit) "arm64" else "arm"}"
            return listOf("$base.tar", "$base.tar.gz")
        }
    }

    internal val DEV = Spec(
        "C development packages", PACKAGES, "devpkgs", STATUS_RESOURCE, DONE_MARKER, GLIBC_SERIES
    )

    /**
     * libatomic1: GCC's library for atomic operations that the processor cannot do in one instruction.
     * Programs built by GCC need it, the Node.js that nvm installs among them (#94); the minimal Ubuntu
     * image has no package that brings it.
     */
    internal val RUNTIME = Spec(
        "Runtime libraries", listOf("libatomic1"), "runtimepkgs",
        "var/lib/cortex/runtimepkgs/status", "var/lib/cortex/runtimepkgs/installed", null
    )

    private val installing = java.util.concurrent.locks.ReentrantLock()

    /**
     * Installs the overlay if this root file system needs it. Never throws.
     *
     * @param openOverlay opens the overlay (a tar file, gzip-compressed or not), or returns null when the app has none
     * @param extract unpacks a tar file into the root file system; true when it worked
     */
    fun ensureInstalled(
        root: File,
        tmpDir: File,
        openOverlay: () -> InputStream?,
        extract: (tar: File, root: File) -> Boolean,
        log: (String) -> Unit = {}
    ): Outcome = ensureInstalled(DEV, root, tmpDir, openOverlay, extract, log)

    internal fun ensureInstalled(
        spec: Spec,
        root: File,
        tmpDir: File,
        openOverlay: () -> InputStream?,
        extract: (tar: File, root: File) -> Boolean,
        log: (String) -> Unit = {}
    ): Outcome {
        if (!installing.tryLock()) return Outcome(Result.BUSY, "another thread is installing")
        return try {
            install(spec, root, tmpDir, openOverlay, extract).also { log("${spec.label}: $it") }
        } catch (t: Throwable) {
            Outcome(Result.FAILED, t.toString()).also { log("${spec.label}: $it") }
        } finally {
            installing.unlock()
        }
    }

    private fun install(
        spec: Spec,
        root: File,
        tmpDir: File,
        openOverlay: () -> InputStream?,
        extract: (File, File) -> Boolean
    ): Outcome {
        val marker = File(root, spec.doneMarker)
        if (marker.exists()) return Outcome(Result.ALREADY_DONE)

        val statusFile = File(root, "var/lib/dpkg/status")
        if (!statusFile.isFile) return Outcome(Result.NOT_POSSIBLE, "no dpkg database")
        val status = statusFile.readText()
        val libc = installedVersion(status, "libc6")
            ?: return Outcome(Result.NOT_POSSIBLE, "libc6 is not installed")
        if (spec.glibcSeries != null && !libc.startsWith("${spec.glibcSeries}-")) {
            return Outcome(Result.NOT_POSSIBLE, "libc6 $libc is not from glibc ${spec.glibcSeries}")
        }
        val present = spec.packages.filter { isInstalled(status, it) }
        if (present.isNotEmpty()) {
            writeMarker(marker, "already registered: ${present.joinToString()}")
            return Outcome(Result.NOT_NEEDED, present.joinToString())
        }

        // The stanzas of an earlier unpacking, if any: no need to unpack again to learn that a
        // dependency is still missing.
        val earlier = File(root, spec.statusResource)
        if (earlier.isFile) {
            val unmet = unmetDepends(status, earlier.readText(), spec.packages)
            if (unmet.isNotEmpty()) return Outcome(Result.NOT_POSSIBLE, "not installed: ${unmet.joinToString()}")
        }

        val overlay = openOverlay() ?: return Outcome(Result.NOT_POSSIBLE, "this build has no overlay")
        val locks = DpkgStatus.tryLock(root) ?: run {
            overlay.close()
            return Outcome(Result.BUSY, "dpkg is in use")
        }
        val tar = File(tmpDir, "${spec.assetBase}.tar")
        try {
            tmpDir.mkdirs()
            overlay.use { raw -> unpackedStream(raw).use { plain -> tar.outputStream().use { plain.copyTo(it) } } }
            if (!extract(tar, root)) return Outcome(Result.FAILED, "unpacking failed")

            val additions = File(root, spec.statusResource)
            if (!additions.isFile) return Outcome(Result.FAILED, "overlay has no status stanzas")
            // Registering a package whose dependency is missing (gcc-NN-base for libatomic1)
            // would leave apt with "unmet dependencies" on every install.
            val unmet = unmetDepends(statusFile.readText(), additions.readText(), spec.packages)
            if (unmet.isNotEmpty()) return Outcome(Result.NOT_POSSIBLE, "not installed: ${unmet.joinToString()}")
            val merged = synchronized(DpkgStatus.lock) {
                val current = statusFile.readText()
                val updated = mergeStatus(current, additions.readText())
                if (updated != null) writeAtomically(statusFile, updated)
                updated != null
            }
            val after = statusFile.readText()
            val missing = spec.packages.filter { !isInstalled(after, it) }
            if (missing.isNotEmpty()) return Outcome(Result.FAILED, "not registered: ${missing.joinToString()}")
            writeMarker(marker, "libc6 $libc: ${spec.packages.joinToString()}")
            return Outcome(Result.INSTALLED, if (merged) "libc6 $libc" else "libc6 $libc, already merged")
        } finally {
            tar.delete()
            locks.close()
        }
    }

    /** [raw] as a plain tar stream, unzipping it when it is gzip-compressed. */
    private fun unpackedStream(raw: InputStream): InputStream {
        val pushback = PushbackInputStream(raw, 2)
        val head = ByteArray(2)
        var n = 0
        while (n < 2) {
            val r = pushback.read(head, n, 2 - n)
            if (r < 0) break
            n += r
        }
        if (n > 0) pushback.unread(head, 0, n)
        val gzip = n == 2 && head[0] == 0x1f.toByte() && head[1] == 0x8b.toByte()
        return if (gzip) GZIPInputStream(pushback) else pushback
    }

    /** The version of an installed package, or null. A package in the status file may also be removed. */
    internal fun installedVersion(status: String, name: String): String? {
        for (stanza in stanzas(status)) {
            if (field(stanza, "Package") != name) continue
            val state = field(stanza, "Status") ?: continue
            if (!state.endsWith(" installed")) continue
            return field(stanza, "Version")
        }
        return null
    }

    internal fun isInstalled(status: String, name: String) = installedVersion(status, name) != null

    /** Names installed in [status], the packages themselves and what they provide. */
    private fun installedNames(status: String): Set<String> {
        val names = HashSet<String>()
        for (stanza in stanzas(status)) {
            if (field(stanza, "Status")?.endsWith(" installed") != true) continue
            field(stanza, "Package")?.let { names.add(it) }
            field(stanza, "Provides")?.split(',')?.forEach { p ->
                val n = relationName(p)
                if (n.isNotEmpty()) names.add(n)
            }
        }
        return names
    }

    private fun relationName(relation: String): String =
        relation.trim().substringBefore(' ').substringBefore('(').substringBefore(':').trim()

    /**
     * The dependencies (Depends and Pre-Depends) of the stanzas in [additions] that neither
     * [status] has installed nor the overlay itself brings ([overlayPackages]). Versions are not
     * compared here: the libc6 series is checked on its own.
     */
    internal fun unmetDepends(status: String, additions: String, overlayPackages: List<String>): List<String> {
        val have = installedNames(status) + overlayPackages
        val unmet = LinkedHashSet<String>()
        for (stanza in stanzas(additions)) {
            for (key in listOf("Pre-Depends", "Depends")) {
                val value = field(stanza, key) ?: continue
                for (clause in value.split(',')) {
                    val alternatives = clause.split('|').map { relationName(it) }.filter { it.isNotEmpty() }
                    if (alternatives.isEmpty()) continue
                    if (alternatives.none { it in have }) unmet.add(alternatives.joinToString(" | "))
                }
            }
        }
        return unmet.toList()
    }

    /**
     * [current] plus the stanzas of [additions] for packages that are not installed in [current], or null
     * when there is nothing to add. A leftover stanza of such a package (removed but not purged, half
     * installed...) is replaced, not kept next to the new one. The result ends like dpkg's own file:
     * stanzas separated by a blank line, a blank line after the last one.
     */
    internal fun mergeStatus(current: String, additions: String): String? {
        val installed = stanzas(current).filter { field(it, "Status")?.endsWith(" installed") == true }
            .mapNotNull { field(it, "Package") }.toSet()
        val fresh = stanzas(additions).filter { field(it, "Package") !in installed }
        if (fresh.isEmpty()) return null
        val replaced = fresh.mapNotNull { field(it, "Package") }.toSet()
        val sb = StringBuilder()
        for (s in stanzas(current)) {
            if (field(s, "Package") !in replaced) sb.append(s.trimEnd('\n')).append("\n\n")
        }
        for (s in fresh) sb.append(s.trimEnd('\n')).append("\n\n")
        return sb.toString()
    }

    private fun stanzas(text: String): List<String> = text.split(Regex("\n{2,}")).filter { it.isNotBlank() }

    private fun field(stanza: String, name: String): String? {
        val prefix = "$name:"
        for (line in stanza.lineSequence()) {
            if (line.startsWith(prefix)) return line.substring(prefix.length).trim()
        }
        return null
    }

    private fun writeAtomically(target: File, text: String) {
        val tmp = File(target.parentFile, target.name + ".cortex-new")
        java.io.FileOutputStream(tmp).use { out ->
            out.write(text.toByteArray(Charsets.UTF_8))
            out.fd.sync()
        }
        tmp.setReadable(true, true)
        tmp.setWritable(true, true)
        if (!tmp.renameTo(target)) {
            tmp.delete()
            throw java.io.IOException("could not replace ${target.path}")
        }
    }

    private fun writeMarker(marker: File, text: String) {
        marker.parentFile?.mkdirs()
        marker.writeText(text + "\n")
    }
}
