package org.cortex.terminal.desktop

import android.app.Activity
import android.text.format.Formatter
import androidx.appcompat.app.AlertDialog
import org.cortex.terminal.MainActivity
import org.cortex.terminal.R
import org.cortex.terminal.view.showInChrome

/**
 * Actions of the desktop add-on: its installation and its removal, each asked first. Both run
 * cortex-desktop in a new session of the terminal, where apt's progress can be read; [onStarted]
 * closes the screen they were asked from, so that the terminal shows it.
 */
object DesktopUi {

    /**
     * What the installation takes, measured on Ubuntu 26.04 (arm64) from a new system: XFCE with its
     * everyday apps 306 MB to download and 1.19 GB on disk, Firefox about 80 MB and 300 MB more.
     */
    const val INSTALL_DOWNLOAD_BYTES = 390_000_000L
    const val INSTALL_DISK_BYTES = 1_500_000_000L

    /** The browser cortex-desktop installs: there is no Firefox for a 32-bit ARM system. */
    internal fun browserName(is64Bit: Boolean = android.os.Process.is64Bit()): String =
        if (is64Bit) "Firefox" else "GNOME Web"

    /** Asks whether to download the desktop (with about how much it takes), then installs it. */
    fun startInstall(activity: Activity, onStarted: () -> Unit) {
        AlertDialog.Builder(activity)
            .setTitle(R.string.desktop_install_title)
            .setMessage(
                activity.getString(
                    R.string.desktop_install_message,
                    Formatter.formatShortFileSize(activity, INSTALL_DOWNLOAD_BYTES),
                    Formatter.formatShortFileSize(activity, INSTALL_DISK_BYTES),
                    browserName()
                )
            )
            .setPositiveButton(R.string.desktop_install_button) { _, _ ->
                MainActivity.pendingSessionCommand = DesktopAddon.installCommand()
                onStarted()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .showInChrome()
    }

    fun showRemoveDialog(activity: Activity, onStarted: () -> Unit) {
        AlertDialog.Builder(activity)
            .setTitle(R.string.pref_desktop_remove_title)
            .setMessage(R.string.desktop_remove_confirm)
            .setPositiveButton(R.string.desktop_remove_button) { _, _ ->
                MainActivity.pendingSessionCommand = "cortex-desktop remove"
                onStarted()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .showInChrome()
    }
}
