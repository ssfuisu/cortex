#!/bin/bash
# login USER in Cortex: a new login shell of that user, as "su - USER".
#
# Ubuntu's login asks for the user's password. root has none (as on every Ubuntu: its account is
# locked, not taken over by someone), so "login root" refused every password that was tried, or
# ended without a word. In Cortex the way to root is sudo or su, which ask for none; that is what
# "login USER" does here too. Every other form (without a name, or with options, as servers that
# let people in from outside call it) is Ubuntu's own login and its password check.
set -u

REAL="${CORTEX_REAL_LOGIN:-/usr/bin/login}"

if [ "$#" = 1 ] && [ -n "$1" ] && [ "${1#-}" = "$1" ] && [ -t 0 ]; then
    if ! getent passwd "$1" >/dev/null 2>&1; then
        echo "login: there is no user named $1" >&2
        exit 1
    fi
    exec su - "$1"
fi
if [ ! -x "$REAL" ]; then
    echo "login: usage: login USER (or: su - USER)" >&2
    exit 1
fi
exec "$REAL" "$@"
