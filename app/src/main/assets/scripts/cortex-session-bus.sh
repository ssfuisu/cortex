#!/usr/bin/env bash
# One D-Bus session bus for all of Cortex's terminals, with GNOME Keyring's Secret Service on it
# (#97). Programs that keep passwords and tokens in the system's credential store (libsecret, the
# keyring crate, Python's keyring, VS Code, git-credential-libsecret...) failed in a plain terminal:
# there was no session bus, or one per "dbus-run-session", and the keyring had to be started and
# unlocked again in every terminal. The bus and the keyring are started once, when the first
# terminal opens after Cortex starts, and every terminal after it finds them.
#
#   cortex-session-bus ensure   start what is missing, print the bus address (the shell's profile)
#   cortex-session-bus unlock   unlock the login keyring with its password (read from the terminal)
#   cortex-session-bus status   what runs
#   cortex-session-bus stop     end the bus and the keyring
#
# Nothing is started while dbus-daemon is not installed. The keyring is started only when
# gnome-keyring is installed; the first time, its login keyring is made with an empty password
# (a lone Enter: there is no screen to ask for one, and the files are the app's own, which no other
# app can read). A login keyring with a password of its own stays locked until
# "cortex-session-bus unlock".
# The X11 desktop (cortex-desktop) keeps a bus of its own; its terminals use that one.

set -u

STATE="${CORTEX_SESSION_STATE:-/tmp/.cortex-session}"
SOCK="$STATE/bus"
ADDRESS="unix:path=$SOCK"
BUS_PID="$STATE/bus.pid"
KEYRING_PID="$STATE/keyring.pid"
LOG="$STATE/session.log"

usage() {
    echo "Usage: cortex-session-bus {ensure|unlock|status|stop}"
}

# A process that has ended but not been waited for (a zombie) is not alive
pid_alive() {
    [ -n "${1:-}" ] && kill -0 "$1" 2>/dev/null || return 1
    case "$(sed -n 's/^State:[[:space:]]*\(.\).*/\1/p' "/proc/$1/status" 2>/dev/null)" in
        Z|X) return 1 ;;
    esac
    return 0
}

# Whether pid $1 is alive and its command line has $2 (Cortex's programs run as the dynamic loader
# with the program as an argument, so the name is looked for in the whole line)
pid_is() {
    local pid="${1:-}" cmd=""
    pid_alive "$pid" || return 1
    [ -r "/proc/$pid/cmdline" ] || return 0
    cmd="$(tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null)"
    [[ "$cmd" == *"$2"* ]]
}

bus_running() {
    [ -S "$SOCK" ] && pid_is "$(cat "$BUS_PID" 2>/dev/null)" dbus-daemon
}

keyring_running() {
    pid_is "$(cat "$KEYRING_PID" 2>/dev/null)" gnome-keyring-daemon
}

prepare_state() {
    mkdir -p "$STATE" 2>/dev/null || return 1
    chmod 700 "$STATE" 2>/dev/null
    return 0
}

start_bus() {
    command -v dbus-daemon >/dev/null 2>&1 || return 1
    prepare_state || return 1
    rm -f "$SOCK" "$BUS_PID"
    # --print-pid to a file: the daemon keeps its end of a pipe open, and $(...) would wait for it
    dbus-daemon --session --address="$ADDRESS" --nopidfile --fork --print-pid=3 3>"$BUS_PID.new" \
        </dev/null >>"$LOG" 2>&1
    local i pid=""
    for i in $(seq 1 50); do
        pid="$(head -n 1 "$BUS_PID.new" 2>/dev/null)"
        [ -n "$pid" ] && [ -S "$SOCK" ] && break
        sleep 0.1
    done
    rm -f "$BUS_PID.new"
    if [ -z "$pid" ] || ! pid_alive "$pid" || [ ! -S "$SOCK" ]; then
        echo "cortex-session-bus: dbus-daemon did not start (see $LOG)" >&2
        return 1
    fi
    echo "$pid" >"$BUS_PID"
}

# The pid of the gnome-keyring-daemon that serves our bus, if one does
find_keyring_pid() {
    local p cmd
    for p in /proc/[0-9]*; do
        [ -r "$p/cmdline" ] || continue
        cmd="$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)"
        case "$cmd" in
            *gnome-keyring-daemon*) ;;
            *) continue ;;
        esac
        if tr '\0' '\n' < "$p/environ" 2>/dev/null | grep -qx "DBUS_SESSION_BUS_ADDRESS=$ADDRESS"; then
            echo "${p#/proc/}"
            return 0
        fi
    done
    return 1
}

# Starts gnome-keyring-daemon on our bus with the login keyring's password $1. The daemon reads the
# password from stdin up to its end, the Enter that ends it included, as when it is typed: an empty
# stdin unlocks nothing, while a lone Enter makes the login keyring the first time and unlocks it
# after. Its output goes to a file: the daemon it leaves behind keeps the parent's stdout.
launch_keyring() {
    printf '%s\n' "$1" | DBUS_SESSION_BUS_ADDRESS="$ADDRESS" gnome-keyring-daemon --unlock --components=secrets \
        >"$STATE/keyring.env" 2>>"$LOG"
}

start_keyring() {
    command -v gnome-keyring-daemon >/dev/null 2>&1 || return 0
    keyring_running && return 0
    local pid
    # One the bus started by itself (D-Bus activation) is taken as it is
    if pid="$(find_keyring_pid)"; then
        echo "$pid" >"$KEYRING_PID"
        return 0
    fi
    launch_keyring '' || true
    local i
    for i in $(seq 1 30); do
        pid="$(find_keyring_pid)" && break
        sleep 0.1
    done
    if [ -n "${pid:-}" ]; then
        echo "$pid" >"$KEYRING_PID"
    else
        echo "cortex-session-bus: gnome-keyring-daemon did not start (see $LOG)" >&2
    fi
    return 0
}

ensure() {
    if ! bus_running; then
        start_bus || return 1
        # A keyring left from the bus before has lost it: it is ended, and one is started on this bus
        local old
        old="$(find_keyring_pid)" && kill "$old" 2>/dev/null
        rm -f "$KEYRING_PID"
    fi
    start_keyring
    echo "$ADDRESS"
}

# Whether the login keyring is locked, as the keyring on our bus answers it: 0 locked, 1 unlocked,
# 2 no answer (no keyring there, no login keyring, or no dbus-send to ask with). Waits up to $1 tenths
# of a second for a keyring that is starting.
login_locked() {
    command -v dbus-send >/dev/null 2>&1 || return 2
    local i out tries="${1:-1}"
    for i in $(seq 1 "$tries"); do
        out="$(DBUS_SESSION_BUS_ADDRESS="$ADDRESS" dbus-send --session --print-reply --reply-timeout=2000 \
            --dest=org.freedesktop.secrets /org/freedesktop/secrets/collection/login \
            org.freedesktop.DBus.Properties.Get string:org.freedesktop.Secret.Collection string:Locked 2>/dev/null)"
        case "$out" in
            *"boolean true"*) return 0 ;;
            *"boolean false"*) return 1 ;;
        esac
        [ "$i" -lt "$tries" ] && sleep 0.1
    done
    return 2
}

unlock() {
    command -v gnome-keyring-daemon >/dev/null 2>&1 || {
        echo "gnome-keyring is not installed (sudo apt install gnome-keyring)" >&2
        return 1
    }
    ensure >/dev/null || return 1
    # Already unlocked (the login keyring Cortex made has an empty password): nothing to ask, and a
    # wrong password must not lock it
    local state=2
    login_locked 10; state=$?
    if [ "$state" -eq 1 ]; then
        echo "The login keyring is already unlocked." >&2
        return 0
    fi
    local password=""
    if [ -t 0 ]; then
        printf 'Login keyring password: ' >&2
        IFS= read -rs password
        echo >&2
    else
        IFS= read -r password || true
    fi
    # The keyring only takes the password when it starts: the running one is ended and started again
    local pid i
    pid="$(cat "$KEYRING_PID" 2>/dev/null)"
    pid_is "$pid" gnome-keyring-daemon || pid="$(find_keyring_pid)"
    if [ -n "$pid" ]; then
        kill "$pid" 2>/dev/null
        for i in $(seq 1 30); do pid_alive "$pid" || break; sleep 0.1; done
    fi
    rm -f "$KEYRING_PID"
    launch_keyring "$password"
    for i in $(seq 1 30); do
        pid="$(find_keyring_pid)" && break
        sleep 0.1
    done
    if [ -z "$pid" ]; then
        echo "cortex-session-bus: gnome-keyring-daemon did not start (see $LOG)" >&2
        return 1
    fi
    echo "$pid" >"$KEYRING_PID"
    # The daemon starts whatever the password: whether it took it is the login keyring's state (#106)
    login_locked 30; state=$?
    if [ "$state" -eq 0 ]; then
        echo "cortex-session-bus: wrong password: the login keyring stays locked" >&2
        [ -n "$password" ] && echo "(the login keyring Cortex makes has an empty password: press Enter alone)" >&2
        return 1
    fi
    return 0
}

status() {
    if bus_running; then
        echo "session bus: running ($ADDRESS)"
    else
        echo "session bus: stopped"
    fi
    if command -v gnome-keyring-daemon >/dev/null 2>&1; then
        if keyring_running; then
            login_locked 1
            case $? in
                0) echo "keyring: running (login keyring locked: cortex-session-bus unlock)" ;;
                1) echo "keyring: running (login keyring unlocked)" ;;
                *) echo "keyring: running" ;;
            esac
        else
            echo "keyring: stopped"
        fi
    else
        echo "keyring: not installed"
    fi
    bus_running
}

stop() {
    local pid
    pid="$(cat "$KEYRING_PID" 2>/dev/null)"
    pid_is "$pid" gnome-keyring-daemon && kill "$pid" 2>/dev/null
    pid="$(cat "$BUS_PID" 2>/dev/null)"
    pid_is "$pid" dbus-daemon && kill "$pid" 2>/dev/null
    rm -f "$KEYRING_PID" "$BUS_PID" "$SOCK" "$STATE/keyring.env"
    return 0
}

case "${1:-}" in
    ensure) ensure ;;
    unlock) unlock ;;
    status) status ;;
    stop) stop ;;
    -h|--help|help) usage ;;
    *) usage >&2; exit 2 ;;
esac
