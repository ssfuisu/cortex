#!/usr/bin/env bash
# What libcortex-hook.so costs per call, counted in instructions, on a computer (no phone needed):
# the hook and tests/bench/micro.c are built for this machine, run on a small fake rootfs with the
# environment a Cortex session has, and counted with valgrind (callgrind). Instruction counts do not
# depend on the machine's load or clock, so a change that makes the hook do more work per call shows
# up as a number that grew, and CI can hold it against a baseline.
#
#   tests/bench/hook-cost.sh                    # prints a Markdown table
#   tests/bench/hook-cost.sh --check BASELINE   # also fails when a test costs more than BASELINE + 10%
#   tests/bench/hook-cost.sh --write BASELINE   # writes the numbers as the new baseline
#
# Each number is the hook's own work per call: the instructions per call with the hook, minus those of
# the same call without it, measured at two iteration counts so that start-up cancels out. For the
# spawn test it is the work in the parent (valgrind does not follow the child). The time a call
# spends in the kernel is not counted: on a phone that is most of the time of a call, so these numbers
# are for comparing versions of the hook, not a measure of speed (tests/bench/run-micro.sh, inside
# Cortex, is that). Needs gcc and valgrind.
set -u
umask 022

here="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
mode=print
baseline=""
case "${1:-}" in
    --check | --write)
        mode="${1#--}"
        baseline="${2:-}"
        if [ -z "$baseline" ]; then
            echo "hook-cost.sh: $1 needs a baseline file" >&2
            exit 64
        fi
        ;;
    -h | --help)
        sed -n '2,18p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
        exit 0
        ;;
    "") ;;
    *)
        echo "hook-cost.sh: unknown argument '$1' (see --help)" >&2
        exit 64
        ;;
esac
# A test may cost this much more than its baseline (percent) before --check fails
TOLERANCE="${HOOK_COST_TOLERANCE:-10}"

for tool in gcc valgrind; do
    command -v "$tool" >/dev/null 2>&1 || { echo "hook-cost.sh: $tool is not installed" >&2; exit 64; }
done

work="$(mktemp -d "${TMPDIR:-/tmp}/cortex-hook-cost.XXXXXX")" || exit 1
trap 'rm -rf "$work"' EXIT
root="$work/root"
arch_dir="$(gcc -print-multiarch 2>/dev/null)"
[ -n "$arch_dir" ] || arch_dir="$(uname -m)-linux-gnu"
# The loader programs of this machine use
ldso="$(readelf -lW /usr/bin/true 2>/dev/null | sed -n 's/.*interpreter: \(.*\)]/\1/p' | head -n 1)"
if [ -z "$ldso" ] || [ ! -e "$ldso" ]; then
    echo "hook-cost.sh: no dynamic linker found" >&2
    exit 1
fi

# The same flags as the release build (.github/workflows/build-release.yml), for this machine
gcc -std=gnu11 -shared -fPIC -O3 -fno-delete-null-pointer-checks -w -Wl,-Bsymbolic-functions \
    -o "$work/hook.so" "$here/app/src/main/cpp/cortex-hook.c" -ldl || { echo "hook-cost.sh: the hook did not build" >&2; exit 1; }
gcc -std=gnu11 -O2 -w -o "$work/micro" "$here/tests/bench/micro.c" || exit 1

# The rootfs: its C library and loader, the files the tests use, Ubuntu 26.04's /bin link
libdir="$root/lib/$arch_dir"
mkdir -p "$libdir" "$root/usr/bin" "$root/usr/local/bin" "$root/etc/alternatives" "$root/etc/profile.d" \
    "$root/tmp" "$root/home/cortex" "$root/usr/lib/aarch64-linux-gnu"
cp -L "$ldso" "$libdir/"
ld_in_root="$libdir/$(basename "$ldso")"
for lib in $(ldd /bin/sh /usr/bin/true "$work/micro" 2>/dev/null | grep -o '/[^ ]*\.so[^ ]*' | sort -u); do
    cp -L "$lib" "$libdir/" 2>/dev/null
done
cp -L /usr/bin/true "$root/usr/bin/true"
cp -L /bin/sh "$root/usr/bin/sh"
cp -L /usr/bin/true "$root/usr/bin/mawk"
cp -L /usr/bin/true "$root/usr/bin/bash" # the access test asks for /usr/bin/bash
ln -s usr/bin "$root/bin"
ln -s /usr/bin/mawk "$root/etc/alternatives/awk"
printf 'root:x:0:0:root:/root:/bin/bash\ncortex:x:1000:1000::/home/cortex:/bin/bash\n' >"$root/etc/passwd"
: >"$root/etc/profile.d/00-env.sh"
cp -L "$libdir/libc.so.6" "$root/usr/lib/aarch64-linux-gnu/libc.so.6" # the stat_deep test's file

# The environment of a Cortex session (runtime/Environment.kt), with this rootfs
ld_path=""
for d in /lib/aarch64-linux-gnu /usr/lib/aarch64-linux-gnu /lib/arm-linux-gnueabihf /usr/lib/arm-linux-gnueabihf \
    /lib /usr/lib /usr/local/lib /usr/lib/systemd /lib/systemd /usr/lib/aarch64-linux-gnu/systemd \
    /lib/aarch64-linux-gnu/systemd /usr/lib/arm-linux-gnueabihf/systemd /lib/arm-linux-gnueabihf/systemd; do
    ld_path="$ld_path${ld_path:+:}$root$d"
done
session_env=(
    TERM=xterm-256color COLORTERM=truecolor HOME="$root/home/cortex" CORTEX_ROOT="$root" TMPDIR="$root/tmp"
    PATH="$root/usr/local/bin:$root/usr/bin:$root/bin:$root/usr/sbin:$root/sbin:/system/bin:/system/xbin"
    LD_LIBRARY_PATH="$ld_path:$libdir" GLIBC_TUNABLES=glibc.pthread.rseq=0 LANG=C.UTF-8 LC_ALL=C.UTF-8
    LOCPATH="$root/usr/lib/locale" USER=cortex LOGNAME=cortex CORTEX_IDS=1000,1000,1000:1000,1000,1000:1000,27
    SHELL=/bin/bash HOSTNAME=localhost DPKG_DEB_THREADS_MAX=1 XZ_OPT=-T1 XZ_DEFAULTS=-T1
    DEBIAN_FRONTEND=noninteractive DEBCONF_FRONTEND=noninteractive DEBCONF_NONINTERACTIVE_SEEN=true
    SSL_CERT_FILE="$root/etc/ssl/certs/ca-certificates.crt" SSL_CERT_DIR="$root/etc/ssl/certs:/system/etc/security/cacerts"
    CURL_CA_BUNDLE="$root/etc/ssl/certs/ca-certificates.crt" TZDIR=/usr/share/zoneinfo TZ=UTC
    GODEBUG=netdns=cgo GCONV_PATH="$root/usr/lib/$arch_dir/gconv" BROWSER=/usr/local/bin/xdg-open SHLVL=1
)
valgrind_bin="$(command -v valgrind)"

# instructions of one run: count TEST N with (hook) or without (none) the hook
count() {
    local how="$1" test="$2" n="$3" out
    if [ "$how" = hook ]; then
        out="$(env -i "${session_env[@]}" "$valgrind_bin" --tool=callgrind --callgrind-out-file=/dev/null \
            "$ld_in_root" --preload "$work/hook.so" --library-path "$libdir" "$work/micro" "$test" "" "$n" 2>&1)"
    else
        out="$(env -i "${session_env[@]}" "$valgrind_bin" --tool=callgrind --callgrind-out-file=/dev/null \
            "$ld_in_root" --library-path "$libdir" "$work/micro" "$test" "$root" "$n" 2>&1)"
    fi
    if printf '%s\n' "$out" | grep -q '^micro:'; then
        printf '%s\n' "$out" | grep '^micro:' | head -n 1 >&2
        return 1
    fi
    printf '%s\n' "$out" | sed -n 's/.*Collected : *\([0-9][0-9]*\).*/\1/p' | tail -n 1
}

# instructions per call: two runs, so that the start-up cancels out
per_call() {
    local how="$1" test="$2" lo="$3" hi="$4" a b
    a="$(count "$how" "$test" "$lo")" || return 1
    b="$(count "$how" "$test" "$hi")" || return 1
    [ -n "$a" ] && [ -n "$b" ] || return 1
    # micro.c runs a warm-up of n/20+1 iterations before the timed n
    awk -v a="$a" -v b="$b" -v lo="$lo" -v hi="$hi" 'BEGIN {
        calls = (hi + int(hi / 20) + 1) - (lo + int(lo / 20) + 1)
        printf "%d", (b - a) / calls + 0.5
    }'
}

# test, iterations (low, high), and whether the call can run without the hook to subtract
tests=(
    "stat 200 2200 yes"
    "stat_miss 200 2200 yes"
    "stat_miss_usrbin 200 2200 yes"
    "lstat_alt_link 200 2200 yes"
    "access 200 2200 yes"
    "open 200 2200 yes"
    "openat_rel 200 2200 yes"
    "readlink 200 2200 yes"
    "readdir 100 600 yes"
    "getcwd 200 2200 yes"
    "write_null 200 2200 yes"
    "spawn_true 20 60 no"
)

declare -A base
if [ "$mode" = check ]; then
    if [ ! -f "$baseline" ]; then
        echo "hook-cost.sh: no baseline file $baseline" >&2
        exit 64
    fi
    while read -r name value; do
        case "$name" in '' | '#'*) continue ;; esac
        base[$name]="$value"
    done <"$baseline"
fi

results=()
failed=0
echo "| call | instructions per call added by the hook | baseline | change |"
echo "|---|---:|---:|---:|"
for entry in "${tests[@]}"; do
    read -r name lo hi subtract <<<"$entry"
    with="$(per_call hook "$name" "$lo" "$hi")" || { echo "| $name | failed | | |"; failed=1; continue; }
    added="$with"
    if [ "$subtract" = yes ]; then
        without="$(per_call none "$name" "$lo" "$hi")" || { echo "| $name | failed without the hook | | |"; failed=1; continue; }
        added=$((with - without))
    fi
    results+=("$name $added")
    b="${base[$name]:-}"
    change=""
    if [ -n "$b" ] && [ "$b" -gt 0 ]; then
        change="$(awk -v n="$added" -v b="$b" 'BEGIN { printf "%+.1f%%", 100 * (n - b) / b }')"
        if awk -v n="$added" -v b="$b" -v t="$TOLERANCE" 'BEGIN { exit !(n > b * (1 + t / 100) + 20) }'; then
            change="$change (more than +$TOLERANCE%)"
            failed=1
        fi
    fi
    echo "| $name | $added | ${b:--} | ${change:--} |"
done

if [ "$mode" = write ]; then
    {
        echo "# Instructions per call that libcortex-hook.so adds (tests/bench/hook-cost.sh --write)."
        echo "# Regenerate after a change that is meant to cost more, and say why in its commit."
        for r in "${results[@]}"; do echo "$r"; done
    } >"$baseline"
    echo
    echo "Baseline written to $baseline"
fi

if [ "$failed" -ne 0 ]; then
    echo
    if [ "$mode" = check ]; then
        echo "hook-cost.sh: a call failed or costs more than its baseline + $TOLERANCE% (see above)." >&2
        echo "If the cost is meant, write a new baseline: tests/bench/hook-cost.sh --write $baseline" >&2
    else
        echo "hook-cost.sh: a call failed (see above)" >&2
    fi
    exit 1
fi
exit 0
