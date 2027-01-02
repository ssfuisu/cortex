# XFCE on translated Android emulators

[Issue #138](https://github.com/ssfuisu/cortex/issues/138) affects ARM64 Ubuntu running on an x86_64 Android emulator with `libndk_translation.so`. The desktop command checks the Android ABI, QEMU flag, native bridge and guest package architecture. Native ARM devices keep the normal install and startup paths.

## Install or refresh the desktop

On a fresh emulator, run `cortex-desktop install --minimal --no-firefox` in Cortex. For an existing XFCE install, rerun that command to fetch the compatibility library, then run `cortex-desktop restart`. Open **Desktop** from the app menu. An earlier manual change to the guest shell or a custom `startxfce4` wrapper can mask the result. Use a fresh app profile for regression testing.

## What changes

- The exec hook handles desktop requests for `/bin/sh` and `/usr/bin/sh` that resolve to dash by launching Bash in sh mode. This covers package scripts and the X server's keyboard compiler. The guest symlink and explicit dash commands stay intact.
- During install and removal, a temporary Python startup module steers package helpers such as `py3compile` away from the subprocess path that hangs under translation. The command removes the module on exit.
- The glycin image loader can abort under translation, leaving a black viewer. The installer downloads the ARM64 GdkPixbuf package using Ubuntu's signed Noble updates index in a temporary directory. It copies only `libgdk_pixbuf-2.0.so.0` into `/usr/local/lib/cortex-xfce-compat`. XFCE and its children search that directory first. The guest's APT sources and packaged libraries stay intact.

The private library comes from a different Ubuntu release. It requires network access during installation and does not receive normal guest package upgrades. Rerun the install command to refresh it. Desktop removal deletes the private copy.

## Regression check

Copy [the emulator test](../tests/e2e/desktop-translation.sh) into the Cortex home directory and run `bash ~/desktop-translation.sh` after installation. It checks shell selection, runs a shebang script, starts the desktop and checks the XFCE panel's loaded libraries. Exit code 77 means the environment is outside the test scope. Open **Desktop** and verify that the panel renders and the Applications menu responds after a cold app restart.
