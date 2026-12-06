#!/bin/sh
# localedef in Cortex: always "--no-archive". glibc finds its locales through LOCPATH here (it reads
# them from inside itself, where Cortex cannot point it at the rootfs), and with LOCPATH set it never
# looks into /usr/lib/locale/locale-archive. locale-gen stores what it makes in that archive unless
# it is told not to, so "locale-gen tr_TR.UTF-8" ended with "done" and the locale was still missing
# ("setlocale: LC_ALL: cannot change locale"). Made as a directory of its own, it is found.
# (In /usr/local/sbin, ahead of /usr/bin both in a shell's PATH and in the one dpkg gives the
# maintainer scripts of the locales package.)
real=/usr/bin/localedef
[ -x "$real" ] || { echo "localedef: $real is missing" >&2; exit 127; }
for arg in "$@"; do
    case "$arg" in
        --no-archive|--list-archive|--add-to-archive|--delete-from-archive|--replace|--help|--usage|--version|-V|-\?)
            exec "$real" "$@"
            ;;
    esac
done
exec "$real" --no-archive "$@"
