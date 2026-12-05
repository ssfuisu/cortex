#!/bin/sh
# bwrap (bubblewrap) in Cortex: Android gives an app no namespaces, so a sandbox of bubblewrap's
# cannot be made here. The real one failed with "Can't read /proc/sys/kernel/overflowuid: Permission
# denied", which its users do not know: GTK's image loader (glycin) then took the sandbox for
# available and every icon and picture failed to load, which ended XFCE's session, panel and desktop
# at once (a black desktop). This answers with bubblewrap's own message for a system without user
# namespaces, which glycin, Flatpak and the others recognize and do without the sandbox.
case "${1:-}" in
    --version|--help|--usage)
        if [ -x /usr/bin/bwrap ]; then exec /usr/bin/bwrap "$@"; fi
        ;;
esac
echo "bwrap: No permissions to create a new namespace, likely because the kernel does not allow non-privileged user namespaces." >&2
exit 1
