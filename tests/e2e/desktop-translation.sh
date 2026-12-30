#!/bin/bash
# Run in Cortex after "cortex-desktop install --minimal --no-firefox" on an
# Android x86_64 AVD. Leave the verified session running for a visual check.
set -eu
[[ $(/system/bin/getprop ro.product.cpu.abi) == x86_64 &&
   $(/system/bin/getprop ro.kernel.qemu) == 1 &&
   $(/system/bin/getprop ro.dalvik.vm.native.bridge) == libndk_translation.so &&
   $(dpkg --print-architecture) == arm64 ]] || { echo "Requires ARM64 on an x86_64 Android emulator"; exit 77; }

# Start with the stock shell. A global symlink workaround would mask regressions.
[[ $(readlink /usr/bin/sh) == dash ]]
[[ -z ${CORTEX_DESKTOP_BASH:-} ]]
/bin/sh -c 'test -z "${BASH_VERSION:-}"'
(
    export CORTEX_DESKTOP_BASH=1
    timeout -k 1 10 /bin/sh -c 'test -n "${BASH_VERSION:-}" && /usr/bin/true && echo "PASS sh child"'
    /bin/dash -c 'test -z "${BASH_VERSION:-}"'
    script=$(mktemp)
    trap 'rm -f "$script"' EXIT
    printf '%s\n' '#!/bin/sh' 'test -n "${BASH_VERSION:-}"' > "$script"
    chmod 755 "$script"
    timeout -k 1 10 "$script"
)
echo "PASS sh shebang and explicit dash"
test -r "$CORTEX_ROOT/usr/local/lib/cortex-xfce-compat/libgdk_pixbuf-2.0.so.0"
cortex-desktop start
for i in {1..60}; do
    for pid in $(pgrep -f '/(usr/)?bin/xfce4-panel' || true); do
        if grep -q '/cortex-xfce-compat/libgdk_pixbuf-2.0.so.0' "/proc/$pid/maps" 2>/dev/null; then
            echo "PASS XFCE panel loaded the private decoder"
            exit 0
        fi
    done
    sleep 1
done
echo "XFCE panel did not load the private decoder" >&2
exit 1
