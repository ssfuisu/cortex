package org.cortex.terminal.runtime

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class AptConfiguratorTest {

    @get:Rule
    val tempFolder = TemporaryFolder()

    @Test
    fun ensureUbuntuSources_writesHttpsDefaultAndRemovesLegacySourcesList() {
        val root = tempFolder.newFolder("rootfs")
        val legacyList = File(root, "etc/apt/sources.list").apply {
            parentFile?.mkdirs()
            writeText("deb http://ports.ubuntu.com/ubuntu-ports resolute main\n")
        }

        AptConfigurator.ensureUbuntuSources(root)

        val ubuntuSources = File(root, "etc/apt/sources.list.d/ubuntu.sources")
        assertTrue("ubuntu.sources must be created", ubuntuSources.exists())
        val content = ubuntuSources.readText()
        assertTrue("ubuntu.sources must use https://", content.contains("URIs: https://ports.ubuntu.com/ubuntu-ports/"))
        assertFalse("ubuntu.sources must not use plaintext http://", content.contains("http://ports.ubuntu.com/ubuntu-ports/"))
        assertTrue("ubuntu.sources must include Signed-By", content.contains("Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg"))
        assertFalse("Legacy sources.list must be removed", legacyList.exists())
    }

    @Test
    fun ensureUbuntuSources_upgradesExistingHttpToHttps() {
        val root = tempFolder.newFolder("rootfs")
        val ubuntuSources = File(root, "etc/apt/sources.list.d/ubuntu.sources").apply {
            parentFile?.mkdirs()
            writeText(
                "Types: deb\n" +
                    "URIs: http://ports.ubuntu.com/ubuntu-ports/\n" +
                    "Suites: resolute resolute-updates\n" +
                    "Components: main universe\n" +
                    "Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n"
            )
        }

        AptConfigurator.ensureUbuntuSources(root)

        val updated = ubuntuSources.readText()
        assertTrue(updated.contains("URIs: https://ports.ubuntu.com/ubuntu-ports/"))
        assertFalse(updated.contains("http://ports.ubuntu.com/ubuntu-ports/"))
        assertTrue(updated.contains("Suites: resolute resolute-updates"))
    }

    @Test
    fun ensureUbuntuSources_preservesCustomValidHttpsSources() {
        val root = tempFolder.newFolder("rootfs")
        val customContent =
            "Types: deb\n" +
                "URIs: https://mirror.example.org/ubuntu-ports/\n" +
                "Suites: resolute resolute-security\n" +
                "Components: main restricted\n" +
                "Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n"
        val ubuntuSources = File(root, "etc/apt/sources.list.d/ubuntu.sources").apply {
            parentFile?.mkdirs()
            writeText(customContent)
        }

        AptConfigurator.ensureUbuntuSources(root)

        assertEquals(customContent, ubuntuSources.readText())
    }

    @Test
    fun ensureUbuntuSources_keepsAChosenHttpMirrorAndUpgradesOnlyUbuntu() {
        val root = tempFolder.newFolder("rootfs")
        val ubuntuSources = File(root, "etc/apt/sources.list.d/ubuntu.sources").apply {
            parentFile?.mkdirs()
            writeText(
                "Types: deb\n" +
                    "URIs: http://mirror.example.org/ubuntu-ports/\n" +
                    "Suites: resolute\n" +
                    "Components: main\n\n" +
                    "Types: deb\n" +
                    "URIs: http://ports.ubuntu.com/ubuntu-ports\n" +
                    "Suites: resolute-security\n" +
                    "Components: main\n"
            )
        }

        AptConfigurator.ensureUbuntuSources(root)

        val updated = ubuntuSources.readText()
        assertTrue(updated.contains("URIs: http://mirror.example.org/ubuntu-ports/"))
        assertTrue(updated.contains("URIs: https://ports.ubuntu.com/ubuntu-ports\n"))
        assertFalse(updated.contains("http://ports.ubuntu.com"))
    }

    @Test
    fun ensureUbuntuSources_replacesAFileWithoutSuites() {
        val root = tempFolder.newFolder("rootfs")
        val ubuntuSources = File(root, "etc/apt/sources.list.d/ubuntu.sources").apply {
            parentFile?.mkdirs()
            writeText("# nothing here\n")
        }

        AptConfigurator.ensureUbuntuSources(root)

        assertEquals(AptConfigurator.DEFAULT_UBUNTU_SOURCES, ubuntuSources.readText())
    }

    @Test
    fun ensureUbuntuSources_keepsTheUsersOwnLinesInSourcesList() {
        val root = tempFolder.newFolder("rootfs")
        val sourcesList = File(root, "etc/apt/sources.list").apply {
            parentFile?.mkdirs()
            writeText(
                "# mine\n" +
                    "deb http://ports.ubuntu.com/ubuntu-ports resolute main\n" +
                    "deb [arch=arm64] https://archive.ubuntu.com/ubuntu resolute universe\n" +
                    "deb [signed-by=/etc/apt/keyrings/x.gpg] https://repo.example.org/apt stable main\n"
            )
        }

        AptConfigurator.ensureUbuntuSources(root)

        assertTrue("sources.list with other servers must stay", sourcesList.exists())
        val left = sourcesList.readText()
        assertTrue(left.contains("https://repo.example.org/apt stable main"))
        assertTrue(left.contains("# mine"))
        assertFalse(left.contains("ports.ubuntu.com"))
        assertFalse(left.contains("archive.ubuntu.com"))
    }

    @Test
    fun prunedSourcesList_isNullWhenOnlyCommentsRemain() {
        assertEquals(
            null,
            AptConfigurator.prunedSourcesList("# moved to ubuntu.sources\n\ndeb-src http://archive.ubuntu.com/ubuntu resolute main\n")
        )
        assertEquals("deb https://x.example/apt a b", AptConfigurator.prunedSourcesList("deb https://x.example/apt a b"))
    }

    @Test
    fun cleanupAptArtifacts_keepsSourcesListWithOtherServers() {
        val root = tempFolder.newFolder("rootfs")
        File(root, "etc/apt/sources.list.d/ubuntu.sources").apply {
            parentFile?.mkdirs()
            writeText(AptConfigurator.DEFAULT_UBUNTU_SOURCES)
        }
        val sourcesList = File(root, "etc/apt/sources.list").apply {
            writeText("deb https://repo.example.org/apt stable main\n")
        }
        val onlyUbuntu = File(root, "etc/apt/sources.list.d/../sources.list")

        AptConfigurator.cleanupAptArtifacts(root)
        assertTrue(sourcesList.exists())

        onlyUbuntu.writeText("deb http://ports.ubuntu.com/ubuntu-ports resolute main\n")
        AptConfigurator.cleanupAptArtifacts(root)
        assertFalse(sourcesList.exists())
    }

    @Test
    fun holdStatusLine_changesOnlyTheFirstWord() {
        assertEquals("Status: hold ok installed", AptConfigurator.holdStatusLine("Status: install ok installed"))
        assertEquals("Status: hold ok half-configured", AptConfigurator.holdStatusLine("Status: deinstall ok half-configured"))
        assertEquals(null, AptConfigurator.holdStatusLine("Status: install ok"))
        assertEquals(null, AptConfigurator.holdStatusLine("Package: libc6"))
    }

    @Test
    fun hasExpectedKeyringDigest_acceptsValidSha256AndRejectsTamperedKeyIdFile() {
        val root = tempFolder.newFolder("rootfs")
        AptConfigurator.ensureKeyrings(root, null)

        val shareKeyring = File(root, "usr/share/keyrings/ubuntu-archive-keyring.gpg")
        assertTrue("Official keyring must exist", shareKeyring.exists())
        assertTrue(
            "Official keyring must pass SHA-256 verification",
            AptConfigurator.hasExpectedKeyringDigest(shareKeyring)
        )

        // Forged file containing the 8-byte key ID 871920D1991BC93C followed by attacker payload
        val forgedKeyring = File(root, "usr/share/keyrings/forged.gpg")
        val keyIdBytes = byteArrayOf(
            0x87.toByte(), 0x19.toByte(), 0x20.toByte(), 0xd1.toByte(),
            0x99.toByte(), 0x1b.toByte(), 0xc9.toByte(), 0x3c.toByte()
        )
        forgedKeyring.writeBytes(keyIdBytes + ByteArray(256) { 0x41 })
        assertFalse(
            "Forged file containing 8-byte key ID must be rejected by SHA-256 check",
            AptConfigurator.hasExpectedKeyringDigest(forgedKeyring)
        )

        // Truncated official keyring must also be rejected
        val originalBytes = shareKeyring.readBytes()
        val truncatedKeyring = File(root, "usr/share/keyrings/truncated.gpg")
        truncatedKeyring.writeBytes(originalBytes.copyOf(originalBytes.size - 1))
        assertFalse(
            "Truncated keyring must be rejected by SHA-256 check",
            AptConfigurator.hasExpectedKeyringDigest(truncatedKeyring)
        )
    }

    @Test
    fun ensureKeyrings_preservesThirdPartyKeyringsAndUserGnupg() {
        val root = tempFolder.newFolder("rootfs")
        val trustedD = File(root, "etc/apt/trusted.gpg.d").apply { mkdirs() }

        val thirdPartyGpg = File(trustedD, "docker-archive-keyring.gpg")
        val thirdPartyGpgBytes = byteArrayOf(0x99.toByte(), 0x01, 0x02, 0x03, 0x04)
        thirdPartyGpg.writeBytes(thirdPartyGpgBytes)

        val thirdPartyAsc = File(trustedD, "nodesource.asc")
        val thirdPartyAscText = "-----BEGIN PGP PUBLIC KEY BLOCK-----\nCustomKey\n-----END PGP PUBLIC KEY BLOCK-----\n"
        thirdPartyAsc.writeText(thirdPartyAscText)

        // Corrupted managed keyring containing only the old 8-byte key ID
        val corruptedManaged = File(trustedD, "ubuntu-keyring-2018-archive.gpg")
        corruptedManaged.writeBytes(
            byteArrayOf(
                0x87.toByte(), 0x19.toByte(), 0x20.toByte(), 0xd1.toByte(),
                0x99.toByte(), 0x1b.toByte(), 0xc9.toByte(), 0x3c.toByte()
            )
        )

        val userGnupg = File(root, "home/.gnupg/trustedkeys.gpg").apply {
            parentFile?.mkdirs()
            writeText("user-personal-keyring")
        }
        val rootGnupg = File(root, "root/.gnupg/trustedkeys.gpg").apply {
            parentFile?.mkdirs()
            writeText("root-personal-keyring")
        }

        AptConfigurator.ensureKeyrings(root, null)

        assertTrue("Third-party .gpg file in trusted.gpg.d must be preserved", thirdPartyGpg.exists())
        assertArrayEquals(thirdPartyGpgBytes, thirdPartyGpg.readBytes())

        assertTrue("Third-party .asc file in trusted.gpg.d must be preserved", thirdPartyAsc.exists())
        assertEquals(thirdPartyAscText, thirdPartyAsc.readText())

        assertFalse("Corrupted managed ubuntu-keyring-2018-archive.gpg must be cleaned up", corruptedManaged.exists())

        val managedTrusted = File(trustedD, "ubuntu-archive-keyring.gpg")
        assertTrue("ubuntu-archive-keyring.gpg in trusted.gpg.d must be installed", managedTrusted.exists())
        assertTrue(AptConfigurator.hasExpectedKeyringDigest(managedTrusted))

        assertEquals("user-personal-keyring", userGnupg.readText())
        assertEquals("root-personal-keyring", rootGnupg.readText())
    }

    @Test
    fun ensureAptSandbox_writesSandboxAndSynchronizedProfileScript() {
        val root = tempFolder.newFolder("rootfs")
        AptConfigurator.ensureAptSandbox(root)

        val sandbox = File(root, "etc/apt/apt.conf.d/01sandbox")
        assertTrue(sandbox.exists())
        val sandboxText = sandbox.readText()
        assertTrue(sandboxText.contains("APT::Sandbox::Seccomp \"false\";"))
        assertTrue(sandboxText.contains("Acquire::AllowInsecureRepositories \"false\";"))
        assertTrue(sandboxText.contains("APT::Get::AllowUnauthenticated \"false\";"))

        val profileCortex = File(root, "etc/profile.d/01cortex.sh")
        assertTrue(profileCortex.exists())
        val profileText = profileCortex.readText()
        assertTrue(profileText.contains("TAR_OPTIONS"))
        assertTrue(profileText.contains("GODEBUG=netdns=cgo"))
        assertTrue(profileText.contains("/etc/cortex/autostart"))
    }
    @Test
    fun ensureAptSandbox_pinsTheGlibcPackagesButNotTheCrossToolchains() {
        val root = tempFolder.newFolder("rootfs")

        AptConfigurator.ensureAptSandbox(root)

        val pins = File(root, "etc/apt/preferences.d/01cortex-pins").readText()
        // stanzas in file order: "Package: <names>" followed by "Pin-Priority: -1"
        val blocks = pins.split("\n\n").map { it.trim() }.filter { it.startsWith("Explanation:") || it.startsWith("Package:") }
        val pinned = blocks.flatMap { block ->
            block.lines().first { it.startsWith("Package:") }.removePrefix("Package:").trim().split(" ")
        }.toSet()
        assertTrue(pinned.containsAll(listOf("libc6", "libc6-dev", "libc6-dbg", "libc-bin", "libc-dev-bin", "locales")))
        // build-essential let apt replace GNU coreutils with the Rust uutils, which need ARMv8.1
        assertTrue(pinned.containsAll(listOf("rust-coreutils", "sudo-rs")))
        // its stand-in must stay installable: build-essential depends on it
        assertFalse(pinned.contains("coreutils-from-uutils"))
        // a glob such as libc6* also blocked the 200 libc6-*-cross packages, which do not touch the runtime libc
        assertFalse("no glob over the libc6 family", pinned.any { it.contains("*") })
        assertTrue(pins.lines().filter { it.startsWith("Pin-Priority:") }.all { it == "Pin-Priority: -1" })
    }

    @Test
    fun ensureAptSandbox_holdsTheInstalledGlibcPackagesInTheStatusFile() {
        val root = tempFolder.newFolder("rootfs")
        val status = File(root, "var/lib/dpkg/status").apply {
            parentFile?.mkdirs()
            writeText(
                "Package: libc6\nStatus: install ok installed\nVersion: 2.43-2ubuntu2\n\n" +
                    "Package: libc-dev-bin\nStatus: install ok installed\nVersion: 2.43-2ubuntu2\n\n" +
                    "Package: libc6-dev\nStatus: install ok installed\nVersion: 2.43-2ubuntu2\n\n" +
                    "Package: bash\nStatus: install ok installed\nVersion: 5.3-2ubuntu1\n"
            )
        }

        AptConfigurator.ensureAptSandbox(root)

        val text = status.readText()
        assertTrue(text.contains("Package: libc6\nStatus: hold ok installed"))
        assertTrue(text.contains("Package: libc-dev-bin\nStatus: hold ok installed"))
        // libc6-dev is protected by the pin; a user who wants it gone can still remove it
        assertTrue(text.contains("Package: libc6-dev\nStatus: install ok installed"))
        assertTrue(text.contains("Package: bash\nStatus: install ok installed"))
    }

    @Test
    fun holdsStamp_ofAnEarlierVersionDoesNotSkipTheChecks() {
        // 1.29.1 wrote "length:time": an unchanged status file of such a system is checked again
        val old = "1234:5678\n"
        assertNotEquals(old, AptConfigurator.holdsStamp(1234, 5678))
        assertEquals(AptConfigurator.holdsStamp(1234, 5678), AptConfigurator.holdsStamp(1234, 5678))
    }

    @Test
    fun uutilsStandIn_isAddedNextToGnuCoreutilsOnly() {
        val gnu = "Package: coreutils-from-gnu\nStatus: install ok installed\nVersion: 0.0.0~ubuntu25\n\n" +
            "Package: bash\nStatus: install ok installed\nVersion: 5.3-2ubuntu1\n"
        val added = AptConfigurator.uutilsStandIn(gnu)
        assertTrue(added != null)
        assertTrue(DevPackages.isInstalled(added!!, "coreutils-from-uutils"))
        assertTrue(DevPackages.isInstalled(added, "coreutils-from-gnu"))
        assertTrue(DevPackages.isInstalled(added, "bash"))
        // it must not provide coreutils-from, which coreutils-from-gnu conflicts with
        assertFalse(AptConfigurator.UUTILS_STAND_IN.contains("Provides:"))
        // once there, nothing more to add
        assertEquals(null, AptConfigurator.uutilsStandIn(added))
        // Ubuntu 24.04 (no coreutils-from-gnu): left alone
        assertEquals(null, AptConfigurator.uutilsStandIn("Package: coreutils\nStatus: install ok installed\nVersion: 9.4\n"))
        // GNU coreutils active and an unused rust-coreutils still installed: build-essential needs the stand-in too
        assertTrue(AptConfigurator.uutilsStandIn(gnu + "\nPackage: rust-coreutils\nStatus: install ok installed\nVersion: 0.10.0\n")?.contains("Package: coreutils-from-uutils") == true)
    }
}
