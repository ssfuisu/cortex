#!/bin/bash
# Cortex systemctl compatibility shim
#
# Options are taken wherever they are, as systemctl takes them ("systemctl enable --now nginx",
# "systemctl is-active --quiet ssh"): they were taken only before the command, and a later one
# became the service's name ("--now" was enabled instead of nginx). The command is the first word
# that is not an option, the units are the others; most commands take several.
USER_MODE=0
QUIET=0
NOW=0
WORDS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --user) USER_MODE=1; shift ;;
        --quiet|-q) QUIET=1; shift ;;
        --now) NOW=1; shift ;;
        --system|--no-reload|--no-block|--global|--runtime|--no-pager|--no-ask-password|--full|-l|--force|-f|--no-legend|--plain|--all|-a)
            shift ;;
        --root=*|--preset-mode=*|--kill-who=*|--signal=*|-s=*|--type=*|-t=*|--state=*|--output=*|-o=*|--property=*|-p=*|--lines=*|-n=*)
            shift ;;
        --root|--preset-mode|--kill-who|--signal|-s|--type|-t|--state|--output|-o|--property|-p|--lines|-n|-H|--host|-M|--machine)
            shift; [ $# -gt 0 ] && shift ;;
        --) shift; WORDS+=("$@"); break ;;
        -*) shift ;;
        *) WORDS+=("$1"); shift ;;
    esac
done

# There is no systemd --user daemon in Cortex; report failure so scripts (e.g. xfce4 xinitrc)
# do not attempt to use systemd user activation.
if [ "$USER_MODE" = 1 ]; then
    exit 1
fi

ACTION="${WORDS[0]:-}"
UNITS=()
for u in "${WORDS[@]:1}"; do
    UNITS+=("${u%.service}")
done
SERVICE="${UNITS[0]:-}"

AUTOSTART_DIR="${CORTEX_AUTOSTART_DIR:-/etc/cortex/autostart}"

validate_service_name() {
    local name="$1"
    if [ -z "$name" ] || [[ ! "$name" =~ ^[a-zA-Z0-9._@-]+$ ]] || [ "$name" = "." ] || [ "$name" = ".." ]; then
        echo "systemctl: invalid service name '$name'" >&2
        exit 1
    fi
}

say() {
    [ "$QUIET" = 1 ] || echo "$@"
}

need_units() {
    if [ "${#UNITS[@]}" -eq 0 ]; then
        echo "Usage: systemctl $ACTION <service>..." >&2
        exit 1
    fi
    local u
    for u in "${UNITS[@]}"; do validate_service_name "$u"; done
}

# Runs `service UNIT ACTION` for each unit; the status is the last failing one's
for_each_unit() {
    local action="$1" u rc=0
    for u in "${UNITS[@]}"; do
        service "$u" "$action" || rc=$?
    done
    return "$rc"
}

case "$ACTION" in
    ""|daemon-reload|daemon-reexec|reset-failed)
        exit 0
        ;;
    is-system-running)
        say "running"
        exit 0
        ;;
    is-active)
        need_units
        rc=0
        for u in "${UNITS[@]}"; do
            if service "$u" status >/dev/null 2>&1; then
                say "active"
            else
                say "inactive"
                rc=3
            fi
        done
        exit "$rc"
        ;;
    is-failed)
        need_units
        for u in "${UNITS[@]}"; do say "inactive"; done
        exit 1
        ;;
    is-enabled)
        need_units
        rc=0
        for u in "${UNITS[@]}"; do
            if [ -f "$AUTOSTART_DIR/$u" ]; then
                say "enabled"
            else
                say "disabled"
                rc=1
            fi
        done
        exit "$rc"
        ;;
    enable)
        need_units
        mkdir -p "$AUTOSTART_DIR"
        rc=0
        for u in "${UNITS[@]}"; do
            touch "$AUTOSTART_DIR/$u"
            say "Enabled $u for automatic startup."
        done
        if [ "$NOW" = 1 ]; then
            for u in "${UNITS[@]}"; do
                service "$u" status >/dev/null 2>&1 || service "$u" start || rc=$?
            done
        fi
        exit "$rc"
        ;;
    disable)
        need_units
        rc=0
        for u in "${UNITS[@]}"; do
            rm -f "$AUTOSTART_DIR/$u"
            say "Disabled $u from automatic startup."
        done
        [ "$NOW" = 1 ] && { for_each_unit stop || rc=$?; }
        exit "$rc"
        ;;
    mask|unmask|preset|revert|link|reenable)
        need_units
        if [ "$ACTION" = reenable ]; then
            mkdir -p "$AUTOSTART_DIR"
            for u in "${UNITS[@]}"; do touch "$AUTOSTART_DIR/$u"; done
        fi
        exit 0
        ;;
    try-restart|condrestart|try-reload-or-restart)
        [ "${#UNITS[@]}" -eq 0 ] && exit 0
        need_units
        rc=0
        for u in "${UNITS[@]}"; do
            if service "$u" status >/dev/null 2>&1; then
                service "$u" restart || rc=$?
            fi
        done
        exit "$rc"
        ;;
    reload-or-restart)
        need_units
        rc=0
        for u in "${UNITS[@]}"; do
            if service "$u" status >/dev/null 2>&1; then
                service "$u" restart || rc=$?
            else
                service "$u" start || rc=$?
            fi
        done
        exit "$rc"
        ;;
    start|stop|restart|reload|force-reload)
        need_units
        for_each_unit "$ACTION"
        exit $?
        ;;
    status)
        need_units
        if [ "$QUIET" = 1 ]; then
            for_each_unit status >/dev/null 2>&1
        else
            for_each_unit status
        fi
        exit $?
        ;;
    list-units|list-unit-files)
        exec service --status-all
        ;;
    *)
        if [ -n "$SERVICE" ]; then
            need_units
            for_each_unit "$ACTION"
            exit $?
        fi
        exit 0
        ;;
esac
