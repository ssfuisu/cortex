package org.cortex.terminal.runtime

import android.annotation.SuppressLint
import android.content.Context
import android.os.Build
import android.util.Base64
import android.util.Log
import java.io.File
import java.security.MessageDigest

object AptConfigurator {
    private const val TAG = "AptConfigurator"

    private const val UBUNTU_ARCHIVE_KEYRING_BASE64 =
        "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"

    // Official SHA-256 of bundled ubuntu-archive-keyring.gpg (2012 Archive, 2012 CD Image, and 2018 Archive keys)
    const val EXPECTED_UBUNTU_KEYRING_SHA256_HEX =
        "80a36b0a6de2f69f49d2df75ef473ccde121e9e190b9ea01d20a4f63778d5c31"

    // Upstream Ubuntu package /usr/share/keyrings/ubuntu-archive-keyring.gpg SHA-256 (without gpg ring trust packets)
    private const val UPSTREAM_UBUNTU_KEYRING_SHA256_HEX =
        "3622da4fd7bc1efd1ad2eb4ba4ed7dc8ea2efca5dbfdc3cab0ee1ee3dc84d3fc"

    internal val EXPECTED_UBUNTU_KEYRING_SHA256: ByteArray =
        hexToBytes(EXPECTED_UBUNTU_KEYRING_SHA256_HEX)

    private val KNOWN_VALID_KEYRING_DIGESTS: List<ByteArray> = listOf(
        EXPECTED_UBUNTU_KEYRING_SHA256,
        hexToBytes(UPSTREAM_UBUNTU_KEYRING_SHA256_HEX),
        hexToBytes("5ebbeeb474034b1fa7e50abbe6f136e177fc826219e01f314b3623f7b3097e96"), // ubuntu-keyring-2018-archive.gpg
        hexToBytes("192b3782ba2e00e05b6521371fbe67847efad3fdd1cfb87621882d833c8703fa")  // ubuntu-keyring-2012-cdimage.gpg
    )

    private val MANAGED_TRUSTED_KEYRINGS = setOf(
        "ubuntu-archive-keyring.gpg",
        "ubuntu-keyring-2018-archive.gpg",
        "ubuntu-keyring-2012-cdimage.gpg"
    )

    internal const val DEFAULT_UBUNTU_SOURCES =
        "Types: deb\n" +
        "URIs: https://ports.ubuntu.com/ubuntu-ports/\n" +
        "Suites: resolute resolute-updates resolute-backports\n" +
        "Components: main restricted universe multiverse\n" +
        "Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n\n" +
        "Types: deb\n" +
        "URIs: https://ports.ubuntu.com/ubuntu-ports/\n" +
        "Suites: resolute-security\n" +
        "Components: main restricted universe multiverse\n" +
        "Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n"

    private fun hexToBytes(hex: String): ByteArray {
        val clean = hex.trim()
        return ByteArray(clean.length / 2) { i ->
            clean.substring(i * 2, i * 2 + 2).toInt(16).toByte()
        }
    }

    internal fun sha256(bytes: ByteArray): ByteArray {
        return MessageDigest.getInstance("SHA-256").digest(bytes)
    }

    @SuppressLint("NewApi")
    internal fun decodeEmbeddedKeyring(): ByteArray {
        if (Build.VERSION.SDK_INT > 0) {
            try {
                val decoded = Base64.decode(UBUNTU_ARCHIVE_KEYRING_BASE64, Base64.DEFAULT)
                if (decoded != null && decoded.isNotEmpty()) {
                    return decoded
                }
            } catch (_: Throwable) {}
        }
        return java.util.Base64.getDecoder().decode(UBUNTU_ARCHIVE_KEYRING_BASE64)
    }

    private fun isValidOpenPgpPublicKeyring(bytes: ByteArray): Boolean {
        if (bytes.size < 256) return false
        val first = bytes[0].toInt() and 0xFF
        if ((first and 0x80) == 0) return false
        val tag = if ((first and 0x40) == 0) {
            (first ushr 2) and 0x0F
        } else {
            first and 0x3F
        }
        return tag == 6
    }

    internal fun loadKeyringBytes(context: Context?, root: File? = null): ByteArray {
        val embedded = decodeEmbeddedKeyring()
        val assetBytes = try {
            context?.assets?.open("ubuntu-archive-keyring.gpg")?.use { it.readBytes() }
        } catch (_: Exception) {
            null
        }
        if (assetBytes != null && assetBytes.isNotEmpty()) {
            val assetDigest = sha256(assetBytes)
            if (KNOWN_VALID_KEYRING_DIGESTS.any { MessageDigest.isEqual(assetDigest, it) } ||
                isValidOpenPgpPublicKeyring(assetBytes)
            ) {
                return assetBytes
            }
        }
        if (root != null) {
            val existingShare = File(root, "usr/share/keyrings/ubuntu-archive-keyring.gpg")
            if (hasExpectedKeyringDigest(existingShare)) {
                return try {
                    existingShare.readBytes()
                } catch (_: Exception) {
                    embedded
                }
            }
        }
        return embedded
    }

    @JvmOverloads
    fun hasExpectedKeyringDigest(
        f: File,
        expectedDigest: ByteArray? = null
    ): Boolean {
        if (!f.exists() || !f.isFile || f.length() <= 0L) return false
        return try {
            val actualDigest = sha256(f.readBytes())
            if (expectedDigest != null) {
                MessageDigest.isEqual(actualDigest, expectedDigest)
            } else {
                KNOWN_VALID_KEYRING_DIGESTS.any { MessageDigest.isEqual(actualDigest, it) }
            }
        } catch (_: Exception) {
            false
        }
    }

    fun ensureAptSandbox(root: File) {
        try {
            val aptConfDir = File(root, "etc/apt/apt.conf.d")
            // Android's Zygote already enforces a strict kernel seccomp-bpf filter on all app
            // processes, and Cortex intercepts UID/GID/chown syscalls in userspace via LD_PRELOAD
            // (libcortex-hook.so). Enabling APT's internal seccomp filter inside the unprivileged
            // _apt method helper conflicts with Android's existing seccomp policy and causes
            // acquire methods (http, https, gpgv) to crash with SIGSYS.
            // Setting APT::Sandbox::Seccomp "false" only disables the redundant child-process
            // syscall filter; repository and package authenticity remain strictly enforced via
            // GPG signatures (Acquire::AllowInsecureRepositories "false",
            // Acquire::AllowDowngradeToInsecureRepositories "false",
            // APT::Get::AllowUnauthenticated "false").
            FileInstaller.install(
                File(aptConfDir, "01sandbox"),
                "APT::Sandbox::User \"root\";\n" +
                "APT::Sandbox::Seccomp \"false\";\n" +
                "Acquire::ForceIPv4 \"true\";\n" +
                "Acquire::Connect::AddrConfig \"false\";\n" +
                "Acquire::SRV \"false\";\n" +
                "Acquire::Languages \"none\";\n" +
                "Acquire::GzipIndexes \"true\";\n" +
                "Acquire::AllowInsecureRepositories \"false\";\n" +
                "Acquire::AllowDowngradeToInsecureRepositories \"false\";\n" +
                "APT::Get::AllowUnauthenticated \"false\";\n" +
                "Dir::dpkg::cputable \"/usr/share/dpkg/cputable\";\n" +
                "Dir::dpkg::tupletable \"/usr/share/dpkg/tupletable\";\n" +
                "Dir::dpkg::triplettable \"/usr/share/dpkg/triplettable\";\n" +
                "DPkg::Install::Recursive \"false\";\n" +
                "Dpkg::Progress-Fancy \"false\";\n" +
                "APT::Color \"false\";\n" +
                "DPkg::Options {\n" +
                "   \"--force-confdef\";\n" +
                "   \"--force-confold\";\n" +
                "   \"--force-unsafe-io\";\n" +
                "};\n",
                420 // 0644
            )

            FileInstaller.install(
                File(aptConfDir, "99sandbox"),
                "APT::Sandbox::User \"root\";\n" +
                "APT::Sandbox::Seccomp \"false\";\n" +
                "Acquire::AllowInsecureRepositories \"false\";\n" +
                "Acquire::AllowDowngradeToInsecureRepositories \"false\";\n" +
                "APT::Get::AllowUnauthenticated \"false\";\n",
                420
            )

            FileInstaller.install(
                File(root, "etc/apt/preferences.d/01cortex-pins"),
                "Explanation: Pin core glibc and linker packages to prevent upgrading to stock upstream packages that fail Android SECCOMP\n" +
                "Package: libc6 libc6-dev libc6-dbg\n" +
                "Pin: release *\n" +
                "Pin-Priority: -1\n\n" +
                "Package: libc-bin\n" +
                "Pin: release *\n" +
                "Pin-Priority: -1\n\n" +
                "Package: libc-dev-bin\n" +
                "Pin: release *\n" +
                "Pin-Priority: -1\n\n" +
                "Package: locales\n" +
                "Pin: release *\n" +
                "Pin-Priority: -1\n\n" +
                // Ubuntu 26.04 switches coreutils to the Rust uutils (and could switch sudo to sudo-rs) as soon
                // as an install such as build-essential lets apt choose: their binaries use ARMv8.1 atomics,
                // which older ARM cores (and the emulator's ARM translator) do not have, so every command after
                // it died with "Illegal instruction", apt and sudo included
                "Explanation: Keep GNU coreutils and sudo: the Rust versions need ARMv8.1 instructions\n" +
                "Package: rust-coreutils sudo-rs\n" +
                "Pin: release *\n" +
                "Pin-Priority: -1\n",
                420
            )

            holdGlibcPackages(root)

            FileInstaller.install(
                File(root, "etc/dpkg/dpkg.cfg.d/01cortex"),
                "force-confdef\n" +
                "force-confold\n" +
                "force-unsafe-io\n" +
                "no-debsig\n",
                420
            )

            // Ubuntu's base image is made without man pages (its dpkg.cfg.d/excludes drops
            // /usr/share/man), so "man ls" found nothing even after man-db was installed. dpkg reads
            // these files in name order and the last pattern that matches wins: this one, after
            // "excludes", lets the packages installed from now on bring their pages.
            FileInstaller.install(
                File(root, "etc/dpkg/dpkg.cfg.d/zz-cortex-man"),
                "# Cortex: keep man pages (Ubuntu's minimal image drops them in \"excludes\")\n" +
                "path-include=/usr/share/man/*\n",
                420
            )

            FileInstaller.install(
                File(root, "etc/profile.d/01cortex.sh"),
                "export DPKG_DEB_THREADS_MAX=1\n" +
                "export XZ_OPT=-T1\n" +
                "export XZ_DEFAULTS=-T1\n" +
                "export TAR_OPTIONS=\"--no-same-owner\"\n" +
                "export DEBIAN_FRONTEND=noninteractive\n" +
                "export DEBCONF_FRONTEND=noninteractive\n" +
                "export DEBCONF_NONINTERACTIVE_SEEN=true\n" +
                "unset PREFIX\n" +
                "export GODEBUG=netdns=cgo\n" +
                "shopt -s checkwinsize 2>/dev/null\n" +
                "if [ -n \"\$CORTEX_ROOT\" ]; then\n" +
                "    export SSL_CERT_FILE=\"\$CORTEX_ROOT/etc/ssl/certs/ca-certificates.crt\"\n" +
                "    export SSL_CERT_DIR=\"\$CORTEX_ROOT/etc/ssl/certs:/system/etc/security/cacerts\"\n" +
                "    export CURL_CA_BUNDLE=\"\$CORTEX_ROOT/etc/ssl/certs/ca-certificates.crt\"\n" +
                "    export NODE_EXTRA_CA_CERTS=\"\$CORTEX_ROOT/etc/ssl/certs/ca-certificates.crt\"\n" +
                "    export REQUESTS_CA_BUNDLE=\"\$CORTEX_ROOT/etc/ssl/certs/ca-certificates.crt\"\n" +
                "else\n" +
                "    export SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt\n" +
                "    export CURL_CA_BUNDLE=/etc/ssl/certs/ca-certificates.crt\n" +
                "fi\n" +
                "export TZDIR=/usr/share/zoneinfo\n" +
                "if [ -d /etc/cortex/autostart ]; then\n" +
                "    for s in /etc/cortex/autostart/*; do\n" +
                "        if [ -f \"\$s\" ]; then\n" +
                "            sname=\"\$(basename \"\$s\")\"\n" +
                "            service \"\$sname\" start >/dev/null 2>&1 || true\n" +
                "        fi\n" +
                "    done\n" +
                "fi\n",
                420
            )

            val policyScript = "#!/bin/sh\nexit 101\n"
            val dummyExitZero = "#!/bin/sh\nexit 0\n"
            val sbinScripts = mapOf(
                "policy-rc.d" to policyScript,
                "ldconfig" to dummyExitZero,
                "start-stop-daemon" to dummyExitZero
            )
            val usrSbinDir = File(root, "usr/sbin")
            val sbinDir = File(root, "sbin")
            val sbinIsOwnDir = sbinDir.exists() && !ElfLinkerPatcher.isSymlink(sbinDir)
            for ((name, script) in sbinScripts) {
                FileInstaller.install(File(usrSbinDir, name), script, 448) // 0700
                if (sbinIsOwnDir) {
                    try {
                        FileInstaller.install(File(sbinDir, name), script, 448)
                    } catch (e: Exception) { Log.w(TAG, "Could not install /sbin/$name", e) }
                }
            }

            File(root, "var/cache/apt/archives/partial").mkdirs()
            File(root, "var/lib/apt/lists/partial").mkdirs()
            File(root, "tmp").mkdirs()
        } catch (e: Exception) {
            Log.e(TAG, "Failed to ensure apt sandbox config", e)
        }
    }

    /**
     * Marks the patched glibc packages "hold" in dpkg's status file. Skipped while apt or dpkg runs
     * (the file is theirs then), and when the file has not changed since the last check: reading and
     * splitting a status file of a few megabytes on every start is not free.
     */
    /** A dpkg Status line with its first word (the wanted action) set to hold, or null if it is not one. */
    internal fun holdStatusLine(line: String): String? {
        val words = line.removePrefix("Status:").trim().split(Regex("\\s+"))
        if (!line.startsWith("Status:") || words.size != 3) return null
        return "Status: hold ${words[1]} ${words[2]}"
    }

    private fun holdGlibcPackages(root: File) {
        val statusFile = File(root, "var/lib/dpkg/status")
        if (!statusFile.isFile) return
        val checked = File(root, "var/lib/cortex/glibc-holds-checked")
        fun stamp() = holdsStamp(statusFile.length(), statusFile.lastModified())
        val lastStamp = try { if (checked.isFile) checked.readText() else null } catch (e: Exception) { null }
        if (lastStamp == stamp()) return
        val locks = DpkgStatus.tryLock(root) ?: return
        try {
            synchronized(DpkgStatus.lock) {
                val content = statusFile.readText()
                val packagesToHold = setOf(
                    "libc6", "libc6:arm64", "libc6:armhf",
                    "libc-bin", "libc-bin:arm64", "libc-bin:armhf",
                    "libc-dev-bin", "libc-dev-bin:arm64", "libc-dev-bin:armhf",
                    "locales", "locales:all"
                )
                var updated = false
                val blocks = content.split(Regex("\\n\\n+"))
                val newBlocks = blocks.map { block ->
                    val pkgLine = block.lines().firstOrNull { it.startsWith("Package:") }
                    val pkgName = pkgLine?.substringAfter(":")?.trim()
                    if (pkgName != null && packagesToHold.contains(pkgName)) {
                        val lines = block.lines().toMutableList()
                        val statusIdx = lines.indexOfFirst { it.startsWith("Status:") }
                        // Only the first word (what is wanted) becomes "hold": the other two are dpkg's
                        // own state of the package. "Status: hold ok installed" written over a package
                        // that an interrupted apt left half-configured made dpkg refuse its database
                        // ("package in state half-configured has no configuration"), and apt then ran no
                        // more. A block without a Status line is left as it is.
                        if (statusIdx != -1) {
                            val held = holdStatusLine(lines[statusIdx])
                            if (held != null && held != lines[statusIdx]) {
                                lines[statusIdx] = held
                                updated = true
                            }
                        }
                        lines.joinToString("\n")
                    } else {
                        block
                    }
                }
                if (updated) {
                    FileInstaller.install(statusFile, newBlocks.joinToString("\n\n") + "\n", 420)
                }
                val withStandIn = uutilsStandIn(statusFile.readText())
                if (withStandIn != null) {
                    FileInstaller.install(statusFile, withStandIn, 420)
                    val list = File(root, "var/lib/dpkg/info/coreutils-from-uutils.list")
                    if (!list.exists()) {
                        list.parentFile?.mkdirs()
                        list.writeText("")
                    }
                }
            }
            FileInstaller.install(checked, stamp(), 384)
        } catch (e: Exception) {
            Log.e(TAG, "Failed to update dpkg status holds", e)
        } finally {
            locks.close()
        }
    }

    /**
     * What [holdGlibcPackages] writes once dpkg's status file is checked. It names the checks' version:
     * a stamp of an earlier version (1.29.1 wrote "length:time") no longer matches, so a status file
     * that did not change since is checked again with what was added (the coreutils-from-uutils
     * stand-in of 1.29.2).
     */
    internal fun holdsStamp(length: Long, modified: Long) = "2:$length:$modified\n"

    /**
     * Ubuntu 26.04's build-essential depends on coreutils-from-uutils, which replaces GNU coreutils with the
     * Rust uutils (rust-coreutils): their binaries use ARMv8.1 atomics that older ARM cores and the
     * emulator's ARM translator do not have, and every command after "apt install build-essential" died
     * with "Illegal instruction", apt and sudo included. rust-coreutils is pinned away (01cortex-pins);
     * this registers an empty coreutils-from-uutils, which provides nothing (so it does not conflict with
     * coreutils-from-gnu), so that build-essential can be installed next to GNU coreutils.
     *
     * Returns [status] with the stand-in added, or null when it is not needed: no GNU coreutils from
     * coreutils-from-gnu (Ubuntu 24.04), or a coreutils-from-uutils already installed (an unused rust-coreutils left
     * installed does not provide it).
     */
    internal fun uutilsStandIn(status: String): String? {
        if (!DevPackages.isInstalled(status, "coreutils-from-gnu")) return null
        if (DevPackages.isInstalled(status, "coreutils-from-uutils")) return null
        return DevPackages.mergeStatus(status, UUTILS_STAND_IN)
    }

    internal const val UUTILS_STAND_IN =
        "Package: coreutils-from-uutils\n" +
        "Status: install ok installed\n" +
        "Priority: optional\n" +
        "Section: admin\n" +
        "Installed-Size: 1\n" +
        "Maintainer: Cortex Terminal\n" +
        "Architecture: all\n" +
        "Version: 0.0.0~ubuntu25+cortex1\n" +
        "Description: stand-in registered by Cortex: GNU coreutils stay installed\n" +
        " build-essential depends on this package, which would replace GNU coreutils with the Rust\n" +
        " uutils. Those need ARMv8.1 instructions that older phones do not have.\n"

    private val UBUNTU_HTTP_ARCHIVE = Regex("http://(ports|archive|security)\\.ubuntu\\.com(?=[/\\s]|$)")

    /**
     * The sources to keep from an existing ubuntu.sources: the file itself, with only the official
     * Ubuntu archives moved from http to https. Mirrors and other servers the user chose stay as
     * they are, whatever their scheme. Null when the file holds no usable stanza (no Suites:).
     */
    internal fun upgradedUbuntuSources(existing: String): String? {
        if (!existing.lineSequence().any { it.trimStart().startsWith("Suites:") }) return null
        val upgraded = existing.replace(UBUNTU_HTTP_ARCHIVE, "https://$1.ubuntu.com")
        return upgraded
    }

    private fun isOfficialUbuntuLine(line: String): Boolean {
        val words = line.trim().split(Regex("\\s+"))
        if (words.isEmpty() || (words[0] != "deb" && words[0] != "deb-src")) return false
        val uri = words.drop(1).firstOrNull { !it.startsWith("[") && !it.endsWith("]") && it.contains("://") }
            ?: return false
        val host = uri.substringAfter("://").substringBefore('/').lowercase()
        return host == "ports.ubuntu.com" || host == "archive.ubuntu.com" || host == "security.ubuntu.com" ||
            host.endsWith(".ports.ubuntu.com") || host.endsWith(".archive.ubuntu.com")
    }

    /**
     * What remains of a one-line-style sources.list once the official Ubuntu archives, which
     * ubuntu.sources already lists, are taken out. Null when nothing but comments and blank lines
     * would be left, so the file can go.
     */
    internal fun prunedSourcesList(text: String): String? {
        val kept = text.lines().filterNot { isOfficialUbuntuLine(it) }
        val useful = kept.any { val t = it.trim(); t.isNotEmpty() && !t.startsWith("#") }
        if (!useful) return null
        return kept.joinToString("\n")
    }

    private fun pruneLegacySourcesList(sourcesList: File) {
        if (!sourcesList.isFile) return
        val text = try { sourcesList.readText() } catch (_: Exception) { return }
        val pruned = prunedSourcesList(text)
        if (pruned == null) {
            sourcesList.delete()
        } else if (pruned != text) {
            FileInstaller.install(sourcesList, pruned, 420) // 0644
        }
    }

    fun ensureUbuntuSources(root: File) {
        try {
            val sourcesDir = File(root, "etc/apt/sources.list.d")
            sourcesDir.mkdirs()
            val ubuntuSources = File(sourcesDir, "ubuntu.sources")

            val existing = if (ubuntuSources.exists() && ubuntuSources.isFile) {
                try { ubuntuSources.readText() } catch (_: Exception) { "" }
            } else {
                ""
            }

            val updatedContent = upgradedUbuntuSources(existing) ?: DEFAULT_UBUNTU_SOURCES
            if (updatedContent != existing) {
                FileInstaller.install(ubuntuSources, updatedContent, 420) // 0644
            }

            pruneLegacySourcesList(File(root, "etc/apt/sources.list"))
        } catch (e: Exception) {
            Log.e(TAG, "Failed to ensure ubuntu.sources", e)
        }
    }

    fun ensureKeyrings(root: File, context: Context? = null) {
        try {
            val shareKeyrings = File(root, "usr/share/keyrings")
            shareKeyrings.mkdirs()
            val trustedD = File(root, "etc/apt/trusted.gpg.d")
            trustedD.mkdirs()
            val aptKeyrings = File(root, "etc/apt/keyrings")
            aptKeyrings.mkdirs()

            val keyBytes = loadKeyringBytes(context, root)
            val expectedDigest = sha256(keyBytes)

            val targetKeyrings = listOf(
                File(shareKeyrings, "ubuntu-archive-keyring.gpg"),
                File(trustedD, "ubuntu-archive-keyring.gpg")
            )

            for (target in targetKeyrings) {
                val isValid = hasExpectedKeyringDigest(target, expectedDigest) ||
                    hasExpectedKeyringDigest(target, EXPECTED_UBUNTU_KEYRING_SHA256)
                if (!isValid) {
                    try {
                        FileInstaller.install(target, keyBytes, 420) // 0644
                        Log.i(TAG, "Wrote verified Ubuntu archive keyring to ${target.absolutePath}")
                    } catch (e: Exception) {
                        Log.e(TAG, "Failed writing keyring to ${target.absolutePath}", e)
                    }
                }
            }

            // Clean up only managed Ubuntu keyrings in trusted.gpg.d if corrupted;
            // never delete third-party or user-managed .gpg / .asc files.
            try {
                trustedD.listFiles()?.forEach { file ->
                    if (file.isFile && file.name in MANAGED_TRUSTED_KEYRINGS) {
                        val isValid = hasExpectedKeyringDigest(file, expectedDigest) ||
                            hasExpectedKeyringDigest(file, EXPECTED_UBUNTU_KEYRING_SHA256)
                        if (!isValid) {
                            if (file.name == "ubuntu-archive-keyring.gpg") {
                                FileInstaller.install(file, keyBytes, 420)
                            } else {
                                file.delete()
                            }
                        }
                    }
                }
            } catch (_: Exception) {}

            // Copy secondary keyrings from assets if available to usr/share/keyrings and etc/apt/keyrings
            if (context != null) {
                val assetKeyrings = listOf(
                    "ubuntu-master-keyring.gpg",
                    "ubuntu-archive-removed-keys.gpg",
                    "ubuntu-keyring-2012-cdimage.gpg",
                    "ubuntu-cloudimage-keyring.gpg"
                )
                for (name in assetKeyrings) {
                    try {
                        val targets = listOf(File(shareKeyrings, name), File(aptKeyrings, name))
                        context.assets.open(name).use { inStream ->
                            val bytes = inStream.readBytes()
                            if (bytes.isNotEmpty() && isValidOpenPgpPublicKeyring(bytes)) {
                                val assetDigest = sha256(bytes)
                                for (target in targets) {
                                    if (!hasExpectedKeyringDigest(target, assetDigest)) {
                                        FileInstaller.install(target, bytes, 420)
                                    }
                                }
                            }
                        }
                    } catch (_: Exception) {}
                }
            }
        } catch (e: Exception) {
            Log.e(TAG, "Failed to ensure keyrings", e)
        }
    }

    /** The lock files of apt and dpkg; holding them all means neither is running. */
    internal fun aptLockFiles(root: File) = listOf(
        File(root, "var/lib/dpkg/lock-frontend"),
        File(root, "var/lib/dpkg/lock"),
        File(root, "var/lib/apt/lists/lock"),
        File(root, "var/cache/apt/archives/lock")
    )

    fun cleanupAptArtifacts(root: File) {
        try {
            val debianSources = File(root, "etc/apt/sources.list.d/debian.sources")
            val ubuntuSources = File(root, "etc/apt/sources.list.d/ubuntu.sources")
            val sourcesList = File(root, "etc/apt/sources.list")
            if (debianSources.exists() || ubuntuSources.exists()) {
                pruneLegacySourcesList(sourcesList)
            }

            val dockerClean = File(root, "etc/apt/apt.conf.d/docker-clean")
            if (dockerClean.exists()) {
                dockerClean.delete()
            }

            // The rest touches apt's and dpkg's working files: only while neither runs (in a session
            // or in root mode), never under a running apt-get.
            val locks = FileLocks.tryLock(aptLockFiles(root)) ?: return
            locks.use {
                // Remove any downloaded or corrupted glibc deb archives
                listOf(
                    File(root, "var/cache/apt/archives"),
                    File(root, "var/cache/apt/archives/partial")
                ).forEach { dir ->
                    if (dir.exists() && dir.isDirectory) {
                        dir.listFiles()?.forEach { file ->
                            val n = file.name
                            if (file.isFile && n.endsWith(".deb")) {
                                if (n.startsWith("libc6") || n.startsWith("libc-bin") || n.startsWith("locales") || n.startsWith("libc-dev-bin")) {
                                    file.delete()
                                }
                            }
                        }
                    }
                }

                // Downloads an interrupted apt-get left behind
                File(root, "var/lib/apt/lists/partial").listFiles()?.forEach { it.delete() }

                // Clean any corrupted MergeList package lists
                val listsDir = File(root, "var/lib/apt/lists")
                if (listsDir.exists() && listsDir.isDirectory) {
                    listsDir.listFiles()?.forEach { file ->
                        if (file.isFile && file.name.endsWith("_Packages")) {
                            var isCorrupted = false
                            try {
                                file.bufferedReader().use { reader ->
                                    var inSection = false
                                    var hasPackageHeader = false
                                    var line: String?
                                    while (reader.readLine().also { line = it } != null) {
                                        val l = line!!
                                        if (l.isEmpty()) {
                                            if (inSection && !hasPackageHeader) {
                                                isCorrupted = true
                                                break
                                            }
                                            inSection = false
                                            hasPackageHeader = false
                                        } else {
                                            if (!inSection) {
                                                inSection = true
                                                if (l.startsWith("Package:")) {
                                                    hasPackageHeader = true
                                                } else {
                                                    isCorrupted = true
                                                    break
                                                }
                                            }
                                        }
                                    }
                                    if (inSection && !hasPackageHeader) {
                                        isCorrupted = true
                                    }
                                }
                            } catch (e: Exception) {
                                isCorrupted = true
                            }
                            if (isCorrupted) {
                                file.delete()
                            }
                        }
                    }
                }
            }
        } catch (e: Exception) {
            Log.e(TAG, "Failed to cleanup apt artifacts", e)
        }
    }
}
