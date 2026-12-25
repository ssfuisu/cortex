#!/bin/bash
# swapon and swapoff in Cortex: Ubuntu's own, and the reason when they cannot work.
#
# The kernel takes a change of the swap space only from the phone's real root (CAP_SYS_ADMIN), which
# no app has: Ubuntu's programs answered "Not superuser." even under sudo. The phone's own swap
# (/dev/block/zram0: memory that Android compresses) is made by Android when it starts, so no file of
# Ubuntu's names it. What only reads (swapon --show, swapon -s) works.
set -u

NAME="${0##*/}"
REAL="${CORTEX_REAL_SBIN:-/usr/sbin}/$NAME"

if [ ! -x "$REAL" ]; then
    echo "$NAME: not found (it is in Ubuntu's package mount: sudo apt install mount)" >&2
    exit 127
fi
exec 3>&1
ERR="$("$REAL" "$@" 2>&1 >&3 3>&-)"
RC=$?
exec 3>&-
[ -n "$ERR" ] && printf '%s\n' "$ERR" >&2
if [ "$RC" != 0 ]; then
    case "$ERR" in
        # "not implemented": Android's filter of system calls refused it before the kernel was asked
        *superuser*|*"not permitted"*|*"ermission denied"*|*"not implemented"*)
            cat >&2 <<EOF
$NAME: Android's kernel lets no app change the swap space, and sudo is root in Cortex's Ubuntu only,
not on the phone. The swap you see (/dev/block/zram0) is Android's own compressed memory. On a rooted
phone, run it as Android's root: tsu
EOF
            ;;
    esac
fi
exit "$RC"
