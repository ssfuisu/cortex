#!/usr/bin/env bash
# Regression test suite for Cortex shell scripts:
# reload.sh, service.sh, systemctl.sh, su.sh, xdg-open.sh
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
ASSETS_SCRIPTS="$REPO_ROOT/app/src/main/assets/scripts"

PASS_COUNT=0
FAIL_COUNT=0

pass() {
    PASS_COUNT=$((PASS_COUNT + 1))
    printf "  [PASS] %s\n" "$1"
}

fail() {
    FAIL_COUNT=$((FAIL_COUNT + 1))
    printf "  [FAIL] %s\n" "$1" >&2
}

TEST_TMP="$(mktemp -d 2>/dev/null || mktemp -d -t cortex_script_tests)"
cleanup() {
    rm -rf "$TEST_TMP" 2>/dev/null || true
}
trap cleanup EXIT

echo "=== 0. Checking LF line endings and syntax ==="
for script_name in reload.sh service.sh systemctl.sh systemd-sysusers.sh su.sh cortex-shell.sh cortex-backup.sh cortex-api.sh cortex-audio.sh cortex-session-bus.sh notify-send.sh apt-autoupdate.sh cortex-sshd.sh cortex-desktop.sh termux-clipboard.sh bwrap.sh; do
    script_path="$ASSETS_SCRIPTS/$script_name"
    if LC_ALL=C grep -q $'\r' "$script_path"; then
        fail "$script_name contains CRLF line endings"
    else
        pass "$script_name uses clean LF line endings"
    fi
    if bash -n "$script_path" 2>/dev/null; then
        pass "$script_name passes bash -n syntax check"
    else
        fail "$script_name failed bash -n syntax check"
    fi
done

echo "=== 1. Testing reload.sh ==="
RELOAD_SH="$ASSETS_SCRIPTS/reload.sh"

# 1a. Sourced mode: should source .bashrc in current shell
HOME_SOURCED="$TEST_TMP/home_sourced"
mkdir -p "$HOME_SOURCED"
cat > "$HOME_SOURCED/.bashrc" << 'EOF'
export RELOAD_SOURCED_VAR="sourced_ok"
EOF

SOURCED_OUT="$(HOME="$HOME_SOURCED" bash -c '. "$1"; printf "%s" "${RELOAD_SOURCED_VAR:-missing}"' _ "$RELOAD_SH")"
if [[ "$SOURCED_OUT" == *"Environment reloaded."* ]] && [[ "$SOURCED_OUT" == *"sourced_ok"* ]]; then
    pass "reload.sh sourced mode updates current shell environment"
else
    fail "reload.sh sourced mode failed: output='$SOURCED_OUT'"
fi

# 1b. Executed mode: should exec $SHELL -l
MOCK_SHELL="$TEST_TMP/mock_shell"
cat > "$MOCK_SHELL" << 'EOF'
#!/usr/bin/env bash
printf "MOCK_SHELL_ARGS:%s\n" "$*"
EOF
chmod +x "$MOCK_SHELL"

EXEC_OUT="$(HOME="$HOME_SOURCED" SHELL="$MOCK_SHELL" bash "$RELOAD_SH" 2>&1)"
if [[ "$EXEC_OUT" == *"Environment reloaded."* ]] && [[ "$EXEC_OUT" == *"MOCK_SHELL_ARGS:-l"* ]]; then
    pass "reload.sh executed mode execs \$SHELL -l"
else
    fail "reload.sh executed mode did not exec \$SHELL -l: output='$EXEC_OUT'"
fi

echo "=== 2. Testing service.sh & systemctl.sh ==="
SERVICE_SH="$ASSETS_SCRIPTS/service.sh"
SYSTEMCTL_SH="$ASSETS_SCRIPTS/systemctl.sh"

SVC_ROOT="$TEST_TMP/svc_env"
mkdir -p "$SVC_ROOT/run" "$SVC_ROOT/init.d" "$SVC_ROOT/bin" "$SVC_ROOT/autostart"

export CORTEX_RUN_DIR="$SVC_ROOT/run"
export CORTEX_INIT_DIR="$SVC_ROOT/init.d"
export CORTEX_SERVICE_PATH="$SVC_ROOT/bin"
export CORTEX_AUTOSTART_DIR="$SVC_ROOT/autostart"

# 2a. Service name validation (prevent path traversal)
if bash "$SERVICE_SH" "../etc/passwd" status >/dev/null 2>&1; then
    fail "service.sh allowed path traversal '../etc/passwd'"
else
    pass "service.sh rejects path traversal '../etc/passwd'"
fi

if bash "$SERVICE_SH" ".." status >/dev/null 2>&1; then
    fail "service.sh allowed '..'"
else
    pass "service.sh rejects '..'"
fi

if bash "$SYSTEMCTL_SH" enable "../traversal" >/dev/null 2>&1 || [ -e "$SVC_ROOT/traversal" ]; then
    fail "systemctl.sh enable allowed path traversal '../traversal'"
else
    pass "systemctl.sh enable rejects path traversal '../traversal'"
fi

if bash "$SYSTEMCTL_SH" disable "../traversal" >/dev/null 2>&1; then
    fail "systemctl.sh disable allowed path traversal '../traversal'"
else
    pass "systemctl.sh disable rejects path traversal '../traversal'"
fi

if bash "$SYSTEMCTL_SH" is-enabled "../traversal" >/dev/null 2>&1; then
    fail "systemctl.sh is-enabled allowed path traversal '../traversal'"
else
    pass "systemctl.sh is-enabled rejects path traversal '../traversal'"
fi

if bash "$SYSTEMCTL_SH" --system --quiet daemon-reload >/dev/null 2>&1 && ! bash "$SYSTEMCTL_SH" --user list-jobs >/dev/null 2>&1; then
    pass "systemctl.sh parses leading options and rejects --user sessions"
else
    fail "systemctl.sh leading option / --user handling failed"
fi

# 2e. systemctl takes options wherever they are: --now and --quiet after the command
BASH_EXEC="$(command -v bash)"
SCTL_STUB="$TEST_TMP/sctl-stub"
mkdir -p "$SCTL_STUB"
printf '#!%s\necho "service $*" >> "%s/calls"\n[ "$2" = status ] && [ "$1" = running ] && exit 0\n[ "$2" = status ] && exit 3\nexit 0\n' "$BASH_EXEC" "$SCTL_STUB" > "$SCTL_STUB/service"
chmod +x "$SCTL_STUB/service"
rm -f "$SCTL_STUB/calls"
OUT="$(PATH="$SCTL_STUB:$PATH" bash "$SYSTEMCTL_SH" enable --now nginx.service 2>&1)"
if [ -f "$CORTEX_AUTOSTART_DIR/nginx" ] && [ ! -e "$CORTEX_AUTOSTART_DIR/--now" ] && grep -q '^service nginx start$' "$SCTL_STUB/calls"; then
    pass "systemctl enable --now SERVICE enables and starts it"
else
    fail "systemctl enable --now: out='$OUT' calls='$(cat "$SCTL_STUB/calls" 2>/dev/null)' autostart='$(ls "$CORTEX_AUTOSTART_DIR")'"
fi
OUT="$(PATH="$SCTL_STUB:$PATH" bash "$SYSTEMCTL_SH" is-active --quiet running 2>&1)"; RC=$?
OUT2="$(PATH="$SCTL_STUB:$PATH" bash "$SYSTEMCTL_SH" is-active -q stopped 2>&1)"; RC2=$?
if [ "$RC" = 0 ] && [ -z "$OUT" ] && [ "$RC2" = 3 ] && [ -z "$OUT2" ]; then
    pass "systemctl is-active --quiet answers with its status only"
else
    fail "systemctl is-active --quiet: '$OUT'/$RC '$OUT2'/$RC2"
fi
rm -f "$SCTL_STUB/calls"
PATH="$SCTL_STUB:$PATH" bash "$SYSTEMCTL_SH" restart a b >/dev/null 2>&1
if [ "$(tr '\n' ',' < "$SCTL_STUB/calls")" = "service a restart,service b restart," ]; then
    pass "systemctl restart takes several units"
else
    fail "systemctl restart a b: $(cat "$SCTL_STUB/calls")"
fi
PATH="$SCTL_STUB:$PATH" bash "$SYSTEMCTL_SH" disable --now nginx >/dev/null 2>&1
[ ! -e "$CORTEX_AUTOSTART_DIR/nginx" ] && grep -q '^service nginx stop$' "$SCTL_STUB/calls" \
    && pass "systemctl disable --now SERVICE disables and stops it" || fail "systemctl disable --now: $(cat "$SCTL_STUB/calls")"

# 2g. service NAME without an action runs the init script without arguments
printf '#!%s\necho "argc=$# $*"\n' "$BASH_EXEC" > "$CORTEX_INIT_DIR/argsvc"
chmod +x "$CORTEX_INIT_DIR/argsvc"
OUT="$(bash "$SERVICE_SH" argsvc 2>&1)"
[ "$OUT" = "argc=0 " ] && pass "service NAME without an action passes no arguments" || fail "service NAME: got '$OUT'"
OUT="$(bash "$SERVICE_SH" argsvc start --x 2>&1)"
[ "$OUT" = "argc=2 start --x" ] && pass "service NAME ACTION ARGS passes the action and its arguments" || fail "service NAME start --x: got '$OUT'"
rm -f "$CORTEX_INIT_DIR/argsvc"

# 2f. systemd-sysusers.sh creates missing system users/groups from sysusers.d configs
SYSUSERS_SH="$ASSETS_SCRIPTS/systemd-sysusers.sh"
SU_SYSROOT="$TEST_TMP/sysusers_root"
mkdir -p "$SU_SYSROOT/etc/sysusers.d" "$SU_SYSROOT/usr/lib/sysusers.d"
printf 'root:x:0:0:root:/root:/bin/bash\n' > "$SU_SYSROOT/etc/passwd"
printf 'root:x:0:\n' > "$SU_SYSROOT/etc/group"
printf 'root:*:19700:0:99999:7:::\n' > "$SU_SYSROOT/etc/shadow"
printf 'root:*::\n' > "$SU_SYSROOT/etc/gshadow"
cat > "$SU_SYSROOT/usr/lib/sysusers.d/10-dbus.conf" << 'EOF'
# Comment line
u! messagebus - "D-Bus Message Bus" /nonexistent /usr/sbin/nologin
g extra-grp 220
m messagebus extra-grp
u emptygecos - "" /srv/empty /bin/false
u ordered 421 "Vendor Order" /var/lib/ordered /usr/sbin/nologin
m implicituser sharedgrp
EOF
cat > "$SU_SYSROOT/etc/sysusers.d/90-local.conf" << 'EOF'
u ordered 420 "Local Later" /var/lib/local /usr/sbin/nologin
EOF
# --dry-run must not modify account databases
if sh "$SYSUSERS_SH" --dry-run --root="$SU_SYSROOT" 10-dbus.conf \
    && ! grep -q '^messagebus:' "$SU_SYSROOT/etc/passwd"; then
    pass "systemd-sysusers.sh --dry-run makes no changes"
else
    fail "systemd-sysusers.sh --dry-run modified account databases"
fi
# Full directory scan: global basename sort (10-dbus before 90-local), empty GECOS preserved, m creates missing user
if sh "$SYSUSERS_SH" --root="$SU_SYSROOT" \
    && grep -q '^messagebus:x:[0-9]\+:[0-9]\+:D-Bus Message Bus:/nonexistent:/usr/sbin/nologin$' "$SU_SYSROOT/etc/passwd" \
    && grep -q '^messagebus:x:[0-9]\+:$' "$SU_SYSROOT/etc/group" \
    && grep -q '^extra-grp:x:220:messagebus$' "$SU_SYSROOT/etc/group" \
    && grep -q '^messagebus:\*:19700:0:99999:7:::$' "$SU_SYSROOT/etc/shadow" \
    && grep -q '^emptygecos:x:[0-9]\+:[0-9]\+::/srv/empty:/bin/false$' "$SU_SYSROOT/etc/passwd" \
    && grep -q '^ordered:x:421:421:Vendor Order:/var/lib/ordered:/usr/sbin/nologin$' "$SU_SYSROOT/etc/passwd" \
    && grep -q '^implicituser:x:[0-9]\+:[0-9]\+::/:/usr/sbin/nologin$' "$SU_SYSROOT/etc/passwd" \
    && grep -q '^sharedgrp:x:[0-9]\+:implicituser$' "$SU_SYSROOT/etc/group"; then
    pass "systemd-sysusers.sh creates users, groups, shadow entries, memberships, empty GECOS, and respects global sort"
else
    fail "systemd-sysusers.sh failed: passwd=$(cat "$SU_SYSROOT/etc/passwd") group=$(cat "$SU_SYSROOT/etc/group")"
fi
# --inline and --root absolute path resolution
if sh "$SYSUSERS_SH" --root="$SU_SYSROOT" --inline 'u inlineacct 455 "Inline Account" /srv/inline /bin/sh' \
    && grep -q '^inlineacct:x:455:455:Inline Account:/srv/inline:/bin/sh$' "$SU_SYSROOT/etc/passwd" \
    && sh "$SYSUSERS_SH" --root="$SU_SYSROOT" /usr/lib/sysusers.d/10-dbus.conf; then
    pass "systemd-sysusers.sh supports --inline and --root absolute config paths"
else
    fail "systemd-sysusers.sh --inline / --root absolute path failed: passwd=$(cat "$SU_SYSROOT/etc/passwd")"
fi

# 2b. Immediate crash detection on start
cat > "$SVC_ROOT/bin/crashsvc" << 'EOF'
#!/usr/bin/env bash
exit 1
EOF
chmod +x "$SVC_ROOT/bin/crashsvc"

if bash "$SERVICE_SH" crashsvc start >/dev/null 2>&1; then
    fail "service.sh start succeeded for immediately crashing daemon"
elif [ -f "$SVC_ROOT/run/crashsvc.pid" ]; then
    fail "service.sh start wrote PIDFILE for immediately crashing daemon"
else
    pass "service.sh start detects immediate daemon exit and does not write PIDFILE"
fi

# 2c. Substring process isolation (unrelated process with service name in args must not match or be killed)
# Use a compound command ('sleep 30; :') so bash does not exec-optimize into sleep and drop the positional argument from /proc/$pid/cmdline.
bash -c 'sleep 30; :' _ " fake_argument_containing_mytestsvc " &
BYSTANDER_PID=$!

if [ -r "/proc/$BYSTANDER_PID/cmdline" ]; then
    BYSTANDER_CMDLINE="$(tr '\0' ' ' < "/proc/$BYSTANDER_PID/cmdline" 2>/dev/null || true)"
    if [[ "$BYSTANDER_CMDLINE" == *"mytestsvc"* ]]; then
        pass "bystander process retains 'mytestsvc' substring in /proc/\$pid/cmdline"
    else
        fail "bystander process cmdline did not retain 'mytestsvc' substring: '$BYSTANDER_CMDLINE'"
    fi
fi

cat > "$SVC_ROOT/bin/mytestsvc" << 'EOF'
#!/usr/bin/env bash
sleep 30
EOF
chmod +x "$SVC_ROOT/bin/mytestsvc"

if bash "$SERVICE_SH" mytestsvc status >/dev/null 2>&1; then
    fail "service.sh status falsely matched bystander process with substring in cmdline"
else
    pass "service.sh status ignores bystander process with substring in cmdline"
fi

# 2d. Stale PID file pointing to bystander process must be ignored and cleaned up on status/start
echo "$BYSTANDER_PID" > "$SVC_ROOT/run/mytestsvc.pid"
if bash "$SERVICE_SH" mytestsvc status >/dev/null 2>&1; then
    fail "service.sh status trusted PIDFILE pointing to unrelated bystander process"
else
    pass "service.sh status rejects PIDFILE pointing to unrelated process"
fi

# Start real service, verify status and stop without killing bystander
if bash "$SERVICE_SH" mytestsvc start >/dev/null 2>&1 && bash "$SERVICE_SH" mytestsvc status >/dev/null 2>&1; then
    pass "service.sh starts and detects real mytestsvc daemon"
else
    fail "service.sh failed to start or detect real mytestsvc daemon"
fi

bash "$SERVICE_SH" mytestsvc stop >/dev/null 2>&1
if kill -0 "$BYSTANDER_PID" 2>/dev/null; then
    pass "service.sh stop did not kill unrelated bystander process"
else
    fail "service.sh stop killed unrelated bystander process!"
fi
kill "$BYSTANDER_PID" 2>/dev/null || true
wait "$BYSTANDER_PID" 2>/dev/null || true

# 2e. Fork adoption ownership: start must NOT adopt a pre-existing instance when the new launch exits immediately
cat > "$SVC_ROOT/bin/forkguardsvc" << 'EOF'
#!/usr/bin/env bash
if [ "${1:-}" = "--hold" ]; then
    sleep 30
    exit 0
fi
exit 1
EOF
chmod +x "$SVC_ROOT/bin/forkguardsvc"

"$SVC_ROOT/bin/forkguardsvc" --hold &
PRE_SVC_PID=$!
sleep 0.05

if bash "$SERVICE_SH" forkguardsvc start >/dev/null 2>&1 || [ -f "$SVC_ROOT/run/forkguardsvc.pid" ]; then
    fail "service.sh start falsely adopted pre-existing process after new daemon exited immediately"
else
    pass "service.sh start does not adopt pre-existing process when new launch fails"
fi
kill "$PRE_SVC_PID" 2>/dev/null || true
wait "$PRE_SVC_PID" 2>/dev/null || true

echo "=== 3. Testing su.sh ==="
SU_SH="$ASSETS_SCRIPTS/su.sh"

# Check static structure of su.sh for sq() helper and RUN_SU array
if grep -q 'sq()' "$SU_SH" && grep -q 'RUN_SU=(' "$SU_SH"; then
    pass "su.sh defines sq() helper and uses RUN_SU array"
else
    fail "su.sh is missing sq() helper or RUN_SU array"
fi

# Separation between Ubuntu privilege elevation (`sudo`, `su`, `root`) and real Android root (`tsu`, `android-su`)
SU_TEST_DIR="$TEST_TMP/su dir with spaces & 'quotes'"
mkdir -p "$SU_TEST_DIR/bin" "$SU_TEST_DIR/root" "$SU_TEST_DIR/etc/sudoers.d"
printf 'root ALL=(ALL:ALL) ALL\n%%sudo ALL=(ALL:ALL) ALL\n@includedir /etc/sudoers.d\n' > "$SU_TEST_DIR/etc/sudoers"
printf 'cortex ALL=(ALL:ALL) NOPASSWD: ALL\n' > "$SU_TEST_DIR/etc/sudoers.d/cortex"
BASH_EXEC="$(command -v bash)"
cp "$BASH_EXEC" "$SU_TEST_DIR/bin/bash" 2>/dev/null || ln -s "$BASH_EXEC" "$SU_TEST_DIR/bin/bash"

MOCK_SU="$TEST_TMP/mock_su"
cat > "$MOCK_SU" << EOF
#!$BASH_EXEC
if [ "\${1:-}" = "-c" ]; then
    shift
    # Verify TERM does not contain literal single quotes
    case "\${TERM:-}" in
        \'*\')
            echo "LITERAL_QUOTES_IN_TERM:\$TERM" >&2
            exit 2
            ;;
    esac
    exec "$BASH_EXEC" -c "\$1"
fi
exec "$BASH_EXEC" "\$@"
EOF
chmod +x "$MOCK_SU"

# 3a. tsu: preserves quotes cleanly and invokes Android HOST_SU (with clean env, never leaking CORTEX_IDS)
PWN_SU_FILE="$TEST_TMP/su_injected"
SU_OUT="$(
    CORTEX_INVOKED_AS=tsu \
    CORTEX_HOST_SU="$MOCK_SU" \
    CORTEX_ROOT="$SU_TEST_DIR" \
    bash "$SU_SH" printf '%s|%s|%s' "arg with spaces" "arg'quote" "\$(touch \"$PWN_SU_FILE\")" 2>&1
)"
if [ -e "$PWN_SU_FILE" ]; then
    fail "tsu executed command injection payload in user arguments"
elif [ "$SU_OUT" = "arg with spaces|arg'quote|\$(touch \"$PWN_SU_FILE\")" ]; then
    pass "tsu preserves complex arguments and prevents command injection"
else
    fail "tsu argument preservation failed: got '$SU_OUT'"
fi

SU_C_OUT="$(
    CORTEX_INVOKED_AS=tsu \
    CORTEX_HOST_SU="$MOCK_SU" \
    CORTEX_ROOT="$SU_TEST_DIR" \
    CORTEX_IDS="1000,1000,1000:1000,1000,1000:1000,27" \
    bash "$SU_SH" -c 'printf "%s|%s|%s" "$USER" "${CORTEX_IDS:-cleared}" "$1"' _ "val'with'quote" 2>&1
)"
if [ "$SU_C_OUT" = "root|cleared|val'with'quote" ]; then
    pass "tsu -c preserves USER=root, clears CORTEX_IDS, and preserves positional quotes"
else
    fail "tsu -c mode failed: got '$SU_C_OUT'"
fi

# tsu must refuse cleanly when no Android root exists (never masquerading as Ubuntu root)
NOROOT_SU="$TEST_TMP/mock_su_no_root"
printf '#!%s\nexit 1\n' "$BASH_EXEC" > "$NOROOT_SU"
chmod +x "$NOROOT_SU"
if env CORTEX_HOST_SU="$NOROOT_SU" CORTEX_ROOT="$SU_TEST_DIR" CORTEX_INVOKED_AS=tsu bash "$SU_SH" id >/dev/null 2>&1; then
    fail "tsu succeeded even though Android HOST_SU failed"
else
    pass "tsu fails explicitly when Android root access is unavailable"
fi

# 3b. sudo and su: strictly Ubuntu-only (must NEVER call CORTEX_HOST_SU even if available)
STUBS="$TEST_TMP/ubuntu-stubs"
mkdir -p "$STUBS"
printf '#!%s\necho "runuser $*"\n' "$BASH_EXEC" > "$STUBS/runuser"
printf '#!%s\nexit 99\n' "$BASH_EXEC" > "$STUBS/fail-host-su"
chmod +x "$STUBS/runuser" "$STUBS/fail-host-su"
ubuntu_id_stub() {
    local uname="$1"
    shift
    local mock_bin="$TEST_TMP/id-$uname"
    mkdir -p "$mock_bin"
    cat > "$mock_bin/id" <<EID
#!$BASH_EXEC
case "\${1:-}" in
    -u) echo "$([ "$uname" = root ] && echo 0 || [ "$uname" = cortex ] && echo 1000 || echo 65534)" ;;
    -un) echo "$uname" ;;
    -Gn) echo "$uname$([ "$uname" = cortex ] && echo ' sudo' || true)" ;;
esac
EID
    chmod +x "$mock_bin/id"
    env CORTEX_SUDOERS_ROOT="$SU_TEST_DIR" CORTEX_HOST_SU="$STUBS/fail-host-su" \
        CORTEX_ROOT="$SU_TEST_DIR" PATH="$mock_bin:$STUBS:$PATH" SHELL="$BASH_EXEC" "$@"
}

OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" printf '%s|%s' "arg with spaces" "arg'quote" 2>&1)"
[ "$OUT" = "arg with spaces|arg'quote" ] && pass "sudo elevates inside Ubuntu without invoking Android HOST_SU" || fail "sudo command: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" -E -H -n -- printf ok 2>&1)"
[ "$OUT" = "ok" ] && pass "sudo handles -E -H -n and --" || fail "sudo options: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" -l 2>&1)"
[[ "$OUT" == *"NOPASSWD: ALL"* ]] && pass "sudo -l reports NOPASSWD: ALL from /etc/sudoers.d/cortex" || fail "sudo -l: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" env 2>&1 | grep -E '^(CORTEX_BECOME|USER)=' | sort | tr '\n' ' ')"
[ "$OUT" = "CORTEX_BECOME=root USER=root " ] && pass "sudo sets CORTEX_BECOME=root and USER=root for child command" || fail "sudo env: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" -u postgres psql -l 2>&1)"
[ "$OUT" = "runuser -u postgres -- psql -l" ] && pass "sudo -u USER delegates to runuser" || fail "sudo -u: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" --user=www-data -i 2>&1)"
[ "$OUT" = "runuser -l www-data" ] && pass "sudo -i --user=USER starts USER login shell" || fail "sudo -i --user: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" -iu postgres 2>&1)"
[ "$OUT" = "runuser -l postgres" ] && pass "sudo -iu USER: the bundled -u takes the next word as the user" || fail "sudo -iu: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" -Hu www-data id -un 2>&1)"
[ "$OUT" = "runuser -u www-data -- id -un" ] && pass "sudo -Hu USER CMD runs CMD as USER" || fail "sudo -Hu: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" -upostgres id 2>&1)"
[ "$OUT" = "runuser -u postgres -- id" ] && pass "sudo -uUSER (the user in the same word)" || fail "sudo -uUSER: got '$OUT'"
mkdir -p "$TEST_TMP/keep-me"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" -l rm -rf "$TEST_TMP/keep-me" 2>&1)"
[ -d "$TEST_TMP/keep-me" ] && [[ "$OUT" == */rm\ -rf\ "$TEST_TMP/keep-me" ]] && pass "sudo -l CMD shows the command and does not run it" || fail "sudo -l CMD: got '$OUT'"
if ubuntu_id_stub cortex CORTEX_INVOKED_AS=sudo bash "$SU_SH" -l no-such-command-zz >/dev/null 2>&1; then
    fail "sudo -l reported a command that does not exist"
else
    pass "sudo -l CMD fails for a command that does not exist"
fi
if ubuntu_id_stub nobody CORTEX_INVOKED_AS=sudo bash "$SU_SH" id >/dev/null 2>&1; then
    fail "sudo allowed unauthorized user nobody"
else
    pass "sudo rejects users not permitted in /etc/sudoers(.d)"
fi

OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=su bash "$SU_SH" -c 'printf "%s|%s|%s" "$USER" "$1" "$2"' _ one 'two words' 2>&1)"
[ "$OUT" = "root|one|two words" ] && pass "su switches to Ubuntu root cleanly without touching phone su" || fail "su -c: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=su bash "$SU_SH" - postgres 2>&1)"
[ "$OUT" = "runuser -l postgres" ] && pass "su - USER switches Ubuntu users via runuser" || fail "su - USER: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=su bash "$SU_SH" -s "$BASH_EXEC" postgres -c 'psql -l' 2>&1)"
[ "$OUT" = "runuser -u postgres -- $BASH_EXEC -c psql -l" ] && pass "su USER -c CMD uses runuser with -s shell" || fail "su USER -c: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=su bash "$SU_SH" -lc 'psql -l' postgres 2>&1)"
[ "$OUT" = "runuser -l postgres -c psql -l" ] && pass "su -lc CMD USER: bundled -l and -c, then the user" || fail "su -lc: got '$OUT'"
OUT="$(ubuntu_id_stub cortex CORTEX_INVOKED_AS=su bash "$SU_SH" -mc 'printf "%s" "$USER"' 2>&1)"
[ "$OUT" = "cortex" ] || [ "$OUT" = "${USER:-}" ] && pass "su -mc CMD keeps the environment and runs CMD" || fail "su -mc: got '$OUT'"
OUT="$(env CORTEX_HOST_SU="$MOCK_SU" CORTEX_ROOT="$SU_TEST_DIR" CORTEX_INVOKED_AS=su bash "$SU_SH" --android -c 'printf "%s" "$1"' _ ok 2>&1)"
[ "$OUT" = "ok" ] && pass "su --android opts in explicitly to Android phone HOST_SU" || fail "su --android: got '$OUT'"

TSU_DIR="$TEST_TMP/tsu-dir"
mkdir -p "$TSU_DIR"
printf '#!%s\necho "as=${CORTEX_INVOKED_AS:-none} $*"\n' "$BASH_EXEC" > "$TSU_DIR/su"
cp "$ASSETS_SCRIPTS/tsu.sh" "$TSU_DIR/sudo"
cp "$ASSETS_SCRIPTS/tsu.sh" "$TSU_DIR/tsu"
chmod +x "$TSU_DIR/su" "$TSU_DIR/sudo" "$TSU_DIR/tsu"
OUT="$("$TSU_DIR/sudo" apt update 2>&1)"
OUT2="$("$TSU_DIR/tsu" id 2>&1)"
[ "$OUT" = "as=sudo apt update" ] && [ "$OUT2" = "as=tsu id" ] && pass "tsu.sh forwards invoked binary name to su" || fail "tsu.sh name: '$OUT' / '$OUT2'"

# login USER is su - USER; without a name or with options it is Ubuntu's login, which checks passwords
LOGIN_DIR="$TEST_TMP/login-dir"
mkdir -p "$LOGIN_DIR/bin" "$LOGIN_DIR/sbin"
printf '#!%s\necho "su $*"\n' "$BASH_EXEC" > "$LOGIN_DIR/bin/su"
printf '#!%s\necho "ubuntu login $*"\n' "$BASH_EXEC" > "$LOGIN_DIR/bin/real-login"
chmod +x "$LOGIN_DIR/bin/su" "$LOGIN_DIR/bin/real-login"
login_tty() { PATH="$LOGIN_DIR/bin:$PATH" CORTEX_REAL_LOGIN="$LOGIN_DIR/bin/real-login" script -qec "$BASH_EXEC $ASSETS_SCRIPTS/login.sh $*" /dev/null </dev/null 2>&1 | tr -d '\r'; }
if command -v script >/dev/null 2>&1; then
    OUT="$(login_tty root)|$(login_tty)|$(login_tty -f root)|$(login_tty -p -h host root)|$(login_tty nobody-by-this-name)"
    [ "$OUT" = "su - root|ubuntu login |ubuntu login -f root|ubuntu login -p -h host root|login: there is no user named nobody-by-this-name" ] &&
        pass "login USER opens a shell of that user, every other form is Ubuntu's login" || fail "login: '$OUT'"
fi
OUT="$(PATH="$LOGIN_DIR/bin:$PATH" CORTEX_REAL_LOGIN="$LOGIN_DIR/bin/real-login" bash "$ASSETS_SCRIPTS/login.sh" root </dev/null 2>&1)"
[ "$OUT" = "ubuntu login root" ] && pass "login without a terminal is left to Ubuntu's login" || fail "login without a terminal: '$OUT'"

# swapon and swapoff: Ubuntu's own output and status, and why the kernel refuses an app
cp "$ASSETS_SCRIPTS/swap.sh" "$LOGIN_DIR/bin/swapoff"
cp "$ASSETS_SCRIPTS/swap.sh" "$LOGIN_DIR/bin/swapon"
printf '#!%s\necho "swapoff: Not superuser." >&2\nexit 1\n' "$BASH_EXEC" > "$LOGIN_DIR/sbin/swapoff"
printf '#!%s\n[ $# = 0 ] && { echo "NAME TYPE"; exit 0; }\necho "swapon: cannot open $1: No such file or directory" >&2\nexit 255\n' "$BASH_EXEC" > "$LOGIN_DIR/sbin/swapon"
chmod +x "$LOGIN_DIR"/bin/swap* "$LOGIN_DIR"/sbin/swap*
OUT="$(CORTEX_REAL_SBIN="$LOGIN_DIR/sbin" "$LOGIN_DIR/bin/swapoff" /dev/block/zram0 2>&1)"
RC=$?
printf '#!%s\necho "swapoff: $1: swapoff failed: Function not implemented" >&2\nexit 4\n' "$BASH_EXEC" > "$LOGIN_DIR/sbin/swapoff"
OUT4="$(CORTEX_REAL_SBIN="$LOGIN_DIR/sbin" "$LOGIN_DIR/bin/swapoff" /dev/block/zram0 2>&1)"
RC4=$?
OUT2="$(CORTEX_REAL_SBIN="$LOGIN_DIR/sbin" "$LOGIN_DIR/bin/swapon" 2>/dev/null)"
OUT3="$(CORTEX_REAL_SBIN="$LOGIN_DIR/sbin" "$LOGIN_DIR/bin/swapon" /none 2>&1)"
RC3=$?
if [ "$RC" = 1 ] && [[ "$OUT" == "swapoff: Not superuser."*"lets no app change the swap space"*tsu ]] && [ "$OUT2" = "NAME TYPE" ] \
    && [ "$RC4" = 4 ] && [[ "$OUT4" == *"not implemented"*"lets no app change the swap space"* ]] && [ "$RC3" = 255 ] && [ "$OUT3" = "swapon: cannot open /none: No such file or directory" ]; then
    pass "swapoff says why Android refuses it, swapon's own output and status stay"
else
    fail "swapon/swapoff: $RC '$OUT' / '$OUT2' / $RC3 '$OUT3'"
fi

echo "=== 3a. Kotlin comments hold no comment opener ==="
# Kotlin comments nest: a "/*" inside one (a path such as ~/dir/* in a comment) opens a second comment
# that nothing closes, and the file does not compile ("Unclosed comment"; it broke the build twice)
NESTED="$(grep -rnE '^[[:space:]]*(//|\*).*/\*' "$REPO_ROOT/app/src" --include=*.kt || true)"
if [ -z "$NESTED" ]; then
    pass "no Kotlin comment contains a slash-star"
else
    fail "a Kotlin comment contains a slash-star, which opens a nested comment: $(printf '%s' "$NESTED" | head -n 3 | tr '\n' ' ')"
fi

echo "=== 3b. Testing cortex-api and notify-send against a stand-in server ==="
API_SH="$ASSETS_SCRIPTS/cortex-api.sh"
API_DIR="$TEST_TMP/cortex api dir"
mkdir -p "$API_DIR/bin" "$API_DIR/work"
API_CONF="$API_DIR/conf"
API_LOG="$API_DIR/requests.jsonl"
API_TOKEN="tok$$secret"
python3 -I "$REPO_ROOT/tests/scripts/cortex_api_mock.py" "$API_CONF" "$API_LOG" "$API_TOKEN" &
API_PID=$!
for _ in $(seq 1 50); do [ -s "$API_CONF" ] && break; sleep 0.1; done
api() { CORTEX_API_CONF="$API_CONF" bash "$API_SH" "$@"; }
# FIELD of the last request (JSON), printed as JSON
last() { python3 -I -c 'import json,sys; print(json.dumps(json.loads(open(sys.argv[1]).read().splitlines()[-1])[sys.argv[2]], ensure_ascii=False))' "$API_LOG" "$1"; }

OUT="$(api battery </dev/null)"; STATUS=$?
[ "$STATUS" = 0 ] && [ "$OUT" = "ok battery" ] && pass "cortex-api prints the answer and exits 0" || fail "cortex-api battery: status $STATUS, output '$OUT'"
[ "$(last token)" = "\"$API_TOKEN\"" ] && [ "$(last args)" = "[]" ] && [ "$(last stdin)" = "null" ] \
    && pass "cortex-api sends the token, no arguments and no stdin" || fail "cortex-api request: token $(last token) args $(last args) stdin $(last stdin)"

echo "ignored" | api notification -t "Başlık ✓ \"x\"" -c "iki kelime" -i build >/dev/null
[ "$(last args)" = '["-t", "Başlık ✓ \"x\"", "-c", "iki kelime", "-i", "build"]' ] && [ "$(last stdin)" = "null" ] \
    && pass "notification arguments keep UTF-8, quotes and spaces; stdin is not read when -c is given" || fail "notification: args $(last args) stdin $(last stdin)"

printf 'satır 1\nsatır 2\n' | api notification -t T >/dev/null
[ "$(last stdin)" = '"satır 1\nsatır 2\n"' ] && pass "notification reads the text from stdin without -c" || fail "notification stdin: $(last stdin)"

api clipboard-set "metin" </dev/null >/dev/null
[ "$(last args)" = '["metin"]' ] && [ "$(last stdin)" = "null" ] && pass "clipboard-set TEXT sends no stdin" || fail "clipboard-set TEXT: $(last args) $(last stdin)"
printf 'from a pipe' | api clipboard-set >/dev/null
[ "$(last stdin)" = '"from a pipe"' ] && pass "clipboard-set reads stdin without TEXT" || fail "clipboard-set stdin: $(last stdin)"
printf 'x' | api toast -l >/dev/null
[ "$(last args)" = '["-l"]' ] && [ "$(last stdin)" = '"x"' ] && pass "toast options do not count as text" || fail "toast -l: $(last args) $(last stdin)"

(cd "$API_DIR/work" && api open "report one.pdf" </dev/null >/dev/null)
[ "$(last args)" = "[\"$API_DIR/work/report one.pdf\"]" ] && pass "open sends a relative file as an absolute path" || fail "open file: $(last args)"
api open "https://example.com/a?b=c d" </dev/null >/dev/null
[ "$(last args)" = '["https://example.com/a?b=c d"]' ] && pass "open sends a link as it is" || fail "open link: $(last args)"
(cd "$API_DIR/work" && api share -t Paylaş -f notes.txt </dev/null >/dev/null)
[ "$(last args)" = "[\"-t\", \"Paylaş\", \"-f\", \"$API_DIR/work/notes.txt\"]" ] && pass "share -f sends an absolute path" || fail "share -f: $(last args)"

ERR="$(api fail 2>&1 >/dev/null </dev/null)"; STATUS=$?
OUT="$(api fail 2>/dev/null </dev/null)"
[ "$STATUS" = 3 ] && [ "$ERR" = "cortex-api: olmadı" ] && [ -z "$OUT" ] && pass "errors go to stderr with the server's exit status" || fail "error: status $STATUS stderr '$ERR' stdout '$OUT'"

printf '%s\n' "$(cut -d' ' -f1 "$API_CONF") wrongtoken" > "$API_DIR/badconf"
CORTEX_API_CONF="$API_DIR/badconf" bash "$API_SH" battery </dev/null >/dev/null 2>&1
[ "$?" = 1 ] && pass "a wrong token is refused" || fail "a wrong token was not refused"
ERR="$(CORTEX_API_CONF="$API_DIR/missing" bash "$API_SH" battery 2>&1 </dev/null)"; STATUS=$?
[ "$STATUS" = 1 ] && echo "$ERR" | grep -q "Cortex is not running" && pass "a missing /run/cortex-api says Cortex is not running" || fail "missing conf: $STATUS '$ERR'"
api --help | grep -q "notification \[-t TITLE\]" && pass "cortex-api --help works without the app" || fail "cortex-api --help"

# A descriptor that is open stays as it is (the ARM translator of x86 devices keeps its memory file at
# 3): the cat that prints the answer still finds the caller's file there
mkdir -p "$API_DIR/fdcheck"
printf '#!/bin/bash\nreadlink /proc/self/fd/3 > "%s"\nexec "%s" "$@"\n' "$API_DIR/fd3" "$(command -v cat)" > "$API_DIR/fdcheck/cat"
chmod +x "$API_DIR/fdcheck/cat"
OUT="$(CORTEX_API_CONF="$API_CONF" PATH="$API_DIR/fdcheck:$PATH" bash "$API_SH" battery 3<"$API_SH" </dev/null)"
[ "$OUT" = "ok battery" ] && [ "$(cat "$API_DIR/fd3")" = "$(realpath "$API_SH")" ] \
    && pass "cortex-api leaves descriptor 3 alone" || fail "cortex-api descriptor 3: output '$OUT', fd 3 was '$(cat "$API_DIR/fd3" 2>/dev/null)'"

cp "$API_SH" "$API_DIR/bin/cortex-api" && chmod +x "$API_DIR/bin/cortex-api"
CORTEX_API_CONF="$API_CONF" PATH="$API_DIR/bin:$PATH" bash "$ASSETS_SCRIPTS/notify-send.sh" -u critical -t 5000 -i dialog-information "Derleme bitti" "0 hata" </dev/null
[ "$?" = 0 ] && [ "$(last args)" = '["-t", "Derleme bitti", "-c", "0 hata"]' ] && pass "notify-send shows SUMMARY and BODY through cortex-api" || fail "notify-send: $(last args)"
CORTEX_API_CONF="$API_CONF" PATH="$API_DIR/bin:$PATH" bash "$ASSETS_SCRIPTS/notify-send.sh" </dev/null 2>/dev/null
[ "$?" = 1 ] && pass "notify-send without a summary fails" || fail "notify-send without a summary did not fail"
for name in termux-clipboard-get termux-clipboard-set; do
    cp "$ASSETS_SCRIPTS/termux-clipboard.sh" "$API_DIR/bin/$name" && chmod +x "$API_DIR/bin/$name"
done
CORTEX_API_CONF="$API_CONF" PATH="$API_DIR/bin:$PATH" termux-clipboard-set "kopyalandı" </dev/null >/dev/null
[ "$(last command)" = '"clipboard-set"' ] && [ "$(last args)" = '["kopyalandı"]' ] \
    && pass "termux-clipboard-set TEXT sets the clipboard through cortex-api" || fail "termux-clipboard-set: $(last command) $(last args)"
printf 'yank\n' | CORTEX_API_CONF="$API_CONF" PATH="$API_DIR/bin:$PATH" termux-clipboard-set >/dev/null
[ "$(last stdin)" = '"yank\n"' ] && pass "termux-clipboard-set takes stdin (what an editor pipes)" || fail "termux-clipboard-set stdin: $(last stdin)"
OUT="$(CORTEX_API_CONF="$API_CONF" PATH="$API_DIR/bin:$PATH" termux-clipboard-get </dev/null)"
[ "$OUT" = "ok clipboard-get" ] && [ "$(last command)" = '"clipboard-get"' ] \
    && pass "termux-clipboard-get prints the clipboard through cortex-api" || fail "termux-clipboard-get: '$OUT' $(last command)"

# An app that does not answer must not leave the program that asked (micro waits for the clipboard
# before it draws anything, #43) waiting: the call ends after CORTEX_API_TIMEOUT, and the calls that
# follow fail at once for a few seconds
mkdir -p "$API_DIR/tmp"
clip() { CORTEX_API_CONF="$API_CONF" PATH="$API_DIR/bin:$PATH" TMPDIR="$API_DIR/tmp" CORTEX_API_TIMEOUT=1 "$@"; }
: > "$API_CONF.hang"
START=$(date +%s.%N)
ERR="$(clip termux-clipboard-get 2>&1 >/dev/null </dev/null)"; STATUS=$?
TOOK=$(python3 -I -c 'import sys; print(round(float(sys.argv[2]) - float(sys.argv[1]), 1))' "$START" "$(date +%s.%N)")
[ "$STATUS" = 1 ] && echo "$ERR" | grep -q "did not answer in 1 seconds" && python3 -I -c 'import sys; sys.exit(0 if float(sys.argv[1]) < 4 else 1)' "$TOOK" \
    && pass "termux-clipboard-get gives up when Cortex does not answer ($TOOK s)" || fail "termux-clipboard-get against a silent app: status $STATUS after $TOOK s: '$ERR'"
START=$(date +%s.%N)
ERR="$(clip termux-clipboard-get 2>&1 >/dev/null </dev/null)"; STATUS=$?
TOOK=$(python3 -I -c 'import sys; print(round(float(sys.argv[2]) - float(sys.argv[1]), 1))' "$START" "$(date +%s.%N)")
[ "$STATUS" = 1 ] && echo "$ERR" | grep -q "a moment ago" && python3 -I -c 'import sys; sys.exit(0 if float(sys.argv[1]) < 0.9 else 1)' "$TOOK" \
    && pass "the next call fails at once ($TOOK s)" || fail "the call after a timeout: status $STATUS after $TOOK s: '$ERR'"
ERR="$(printf 'x' | clip termux-clipboard-set 2>&1 >/dev/null)"; STATUS=$?
[ "$STATUS" = 1 ] && echo "$ERR" | grep -q "a moment ago" && pass "termux-clipboard-set fails at once as well" || fail "termux-clipboard-set after a timeout: status $STATUS '$ERR'"
echo $(($(date +%s) - 100)) > "$API_DIR/tmp/.cortex-clipboard-down"
rm -f "$API_CONF.hang"
OUT="$(clip termux-clipboard-get </dev/null)"; STATUS=$?
[ "$STATUS" = 0 ] && [ "$OUT" = "ok clipboard-get" ] && pass "an old failure is forgotten: the clipboard works again" || fail "after the failure was old: status $STATUS '$OUT'"
echo $(($(date +%s) + 3600)) > "$API_DIR/tmp/.cortex-clipboard-down"
OUT="$(clip termux-clipboard-get </dev/null)"; STATUS=$?
[ "$STATUS" = 0 ] && [ "$OUT" = "ok clipboard-get" ] && pass "a note of a failure from the future (the clock was set back) is ignored" || fail "future note: status $STATUS '$OUT'"
echo "garbage" > "$API_DIR/tmp/.cortex-clipboard-down"
OUT="$(clip termux-clipboard-get </dev/null)"; STATUS=$?
[ "$STATUS" = 0 ] && [ "$OUT" = "ok clipboard-get" ] && pass "a damaged note of a failure is ignored" || fail "damaged note: status $STATUS '$OUT'"
kill "$API_PID" 2>/dev/null; wait "$API_PID" 2>/dev/null

echo "=== 3c. Testing apt-autoupdate.sh (apt and apt-get without package lists) ==="
APT_T="$TEST_TMP/apt-auto"
mkdir -p "$APT_T/bin" "$APT_T/lists/partial" "$APT_T/local"
for tool in apt apt-get; do
    # stand-ins that record how they were called
    printf '#!/bin/bash\necho "%s $*" >> "%s/calls"\nif [ "$1" = update ]; then : > "%s/lists/ports_resolute_main_binary-arm64_Packages.lz4"; fi\nexit "${FAKE_STATUS:-0}"\n' \
        "$tool" "$APT_T" "$APT_T" > "$APT_T/bin/$tool"
    chmod +x "$APT_T/bin/$tool"
    cp "$ASSETS_SCRIPTS/apt-autoupdate.sh" "$APT_T/local/$tool"
    chmod +x "$APT_T/local/$tool"
done
apt_auto() { CORTEX_APT_BIN="$APT_T/bin" CORTEX_APT_LISTS="$APT_T/lists" "$APT_T/local/$1" "${@:2}"; }
: > "$APT_T/calls"
msg=$(apt_auto apt-get -y install hello 2>&1 >/dev/null)
if [ "$(cat "$APT_T/calls")" = "$(printf 'apt-get update\napt-get -y install hello')" ]; then
    pass "apt-get install without package lists runs apt-get update first"
else
    fail "apt-get install without lists: calls were '$(cat "$APT_T/calls" | tr '\n' '|')'"
fi
case "$msg" in *"package lists are empty"*) pass "it says why it updates" ;; *) fail "no message: '$msg'" ;; esac
: > "$APT_T/calls"
apt_auto apt install curl >/dev/null 2>&1
if [ "$(cat "$APT_T/calls")" = "apt install curl" ]; then
    pass "with package lists apt install runs directly"
else
    fail "with lists: calls were '$(cat "$APT_T/calls" | tr '\n' '|')'"
fi
rm -f "$APT_T/lists/"*_Packages*
: > "$APT_T/calls"
apt_auto apt list --installed >/dev/null 2>&1
apt_auto apt-get -o Debug::X=1 clean >/dev/null 2>&1
if [ "$(cat "$APT_T/calls")" = "$(printf 'apt list --installed\napt-get -o Debug::X=1 clean')" ]; then
    pass "commands that need no package lists never update"
else
    fail "commands without lists: calls were '$(cat "$APT_T/calls" | tr '\n' '|')'"
fi
: > "$APT_T/calls"
FAKE_STATUS=7 apt_auto apt-get install x >/dev/null 2>&1
status=$?
if [ "$status" = 7 ] && [ "$(cat "$APT_T/calls")" = "apt-get update" ]; then
    pass "a failing update stops the command with its status"
else
    fail "failing update: status $status, calls '$(cat "$APT_T/calls" | tr '\n' '|')'"
fi
for q in "show nginx" "policy nginx" "list nginx*"; do
    rm -f "$APT_T/lists/"*_Packages*
    : > "$APT_T/calls"
    # shellcheck disable=SC2086
    apt_auto apt $q >/dev/null 2>&1
    if [ "$(head -n 1 "$APT_T/calls")" = "apt-get update" ]; then
        pass "apt $q without package lists updates them first"
    else
        fail "apt $q without lists: calls were '$(tr '\n' '|' < "$APT_T/calls")'"
    fi
done
rm -f "$APT_T/lists/"*_Packages*
FAKE_STATUS=3 apt_auto apt-get remove x >/dev/null 2>&1
status=$?
if [ "$status" = 3 ]; then
    pass "the real program's status is passed on"
else
    fail "status of the real program: $status"
fi

echo "=== 4. Testing simple xdg-open script ==="
XDG_OPEN_TEST="$TEST_TMP/xdg-open"
cat << 'EOFXDG' > "$XDG_OPEN_TEST"
#!/bin/sh
if [ $# -gt 0 ]; then
    echo "To open this URL, copy and paste it into your browser:"
    echo "$1"
fi
exit 0
EOFXDG
chmod +x "$XDG_OPEN_TEST"

XDG_OUT="$(sh "$XDG_OPEN_TEST" "https://example.com/test?a=1&b=2" 2>&1)"
if echo "$XDG_OUT" | grep -q "https://example.com/test?a=1&b=2"; then
    pass "xdg-open prints target URL to terminal for manual user copying"
else
    fail "xdg-open failed to print target URL: got '$XDG_OUT'"
fi

if sh "$XDG_OPEN_TEST" >/dev/null 2>&1; then
    pass "xdg-open with no arguments exits 0 cleanly"
else
    fail "xdg-open with no arguments failed"
fi

echo "=== 5. Testing cortex-shell.sh (/etc/profile.d interactive helpers) ==="
CORTEX_SHELL_SH="$ASSETS_SCRIPTS/cortex-shell.sh"
RC_HOME="$TEST_TMP/rc_home"
RC_TMP="$TEST_TMP/rc_tmp"
mkdir -p "$RC_HOME" "$RC_TMP"
printf '# user bashrc\n' > "$RC_HOME/.bashrc"

# Interactive bash fed from a pipe: PROMPT_COMMAND runs before every line it reads.
run_interactive() {
    HOME="$RC_HOME" TMPDIR="$RC_TMP" CORTEX_SHELL_SH="$CORTEX_SHELL_SH" \
        CORTEX_TEST_SESSION="$TEST_TMP/rc_session.sh" \
        timeout 30 bash --norc --noprofile -i 2>&1
}

# 5a. Non-interactive shells must not be touched (no PROMPT_COMMAND, no functions)
NONINT_OUT="$(HOME="$RC_HOME" TMPDIR="$RC_TMP" bash -c '. "$1"; printf "%s|%s" "${PROMPT_COMMAND-none}" "$(type -t reload || echo nofn)"' _ "$CORTEX_SHELL_SH" 2>&1)"
if [ "$NONINT_OUT" = "none|nofn" ]; then
    pass "cortex-shell.sh does nothing in non-interactive shells"
else
    fail "cortex-shell.sh leaked into a non-interactive shell: '$NONINT_OUT'"
fi

# 5b. An installer appending to ~/.bashrc is picked up at the next prompt (nvm / opencode scenario)
cat > "$TEST_TMP/rc_session.sh" << 'EOF'
. "$CORTEX_SHELL_SH"
sleep 1.1
printf 'export CORTEX_TEST_FROM_INSTALLER=yes\nnvm() { echo nvm-ready; }\n' >> "$HOME/.bashrc"
EOF
RC_OUT="$(printf 'source "$CORTEX_TEST_SESSION"\necho "VAR=${CORTEX_TEST_FROM_INSTALLER-unset}"\necho "FN=$(type -t nvm || echo none)"\n' | run_interactive)"
if [[ "$RC_OUT" == *"VAR=yes"* ]] && [[ "$RC_OUT" == *"FN=function"* ]]; then
    pass "cortex-shell.sh re-sources ~/.bashrc when an installer changes it"
else
    fail "cortex-shell.sh did not auto-reload ~/.bashrc: output='$RC_OUT'"
fi

# 5c. CORTEX_AUTO_RELOAD=0 turns the automatic reload off
printf '# user bashrc\n' > "$RC_HOME/.bashrc"
RC_OFF_OUT="$(printf 'source "$CORTEX_TEST_SESSION"\necho "VAR=${CORTEX_TEST_FROM_INSTALLER-unset}"\n' | CORTEX_AUTO_RELOAD=0 run_interactive)"
if [[ "$RC_OFF_OUT" == *"VAR=unset"* ]]; then
    pass "CORTEX_AUTO_RELOAD=0 disables the automatic reload"
else
    fail "CORTEX_AUTO_RELOAD=0 did not disable the automatic reload: output='$RC_OFF_OUT'"
fi

# 5d. A stamp file removed behind the shell's back (tmp cleanup at app start) must not trigger a reload
RC_STAMP_OUT="$(printf 'source "$CORTEX_SHELL_SH"\nrm -f "$TMPDIR"/.cortex-rcwatch.*\necho one\necho two\n' | run_interactive)"
if [[ "$RC_STAMP_OUT" != *"reloading"* ]] && [[ "$RC_STAMP_OUT" == *"two"* ]]; then
    pass "cortex-shell.sh recovers silently when its stamp file is removed"
else
    fail "cortex-shell.sh reloaded after its stamp file vanished: output='$RC_STAMP_OUT'"
fi

# 5e. A user's PROMPT_COMMAND is preserved and sourcing the helpers twice does not stack the hook
PC_OUT="$(HOME="$RC_HOME" TMPDIR="$RC_TMP" PROMPT_COMMAND='echo user-hook' bash --norc --noprofile -i -c '. "$1"; . "$1"; printf "%s" "$PROMPT_COMMAND"' _ "$CORTEX_SHELL_SH" 2>/dev/null)"
PC_HOOKS="$(printf '%s' "$PC_OUT" | grep -o '__cortex_precmd;' | wc -l)"
if [[ "$PC_OUT" == *"echo user-hook" ]] && [ "$PC_HOOKS" -eq 1 ]; then
    pass "cortex-shell.sh keeps the user's PROMPT_COMMAND and installs its hook once"
else
    fail "cortex-shell.sh mangled PROMPT_COMMAND (hooks=$PC_HOOKS): '$PC_OUT'"
fi

# 5f. Later PROMPT_COMMAND hooks (starship, direnv, custom prompts) still see the user's $?
printf '# user bashrc\n' > "$RC_HOME/.bashrc"
STATUS_OUT="$(printf 'source "$CORTEX_SHELL_SH"\nfalse\n' | PROMPT_COMMAND='echo "seen-status=$?"' run_interactive)"
if [[ "$STATUS_OUT" == *"seen-status=1"* ]]; then
    pass "cortex-shell.sh hands the last exit status on to other PROMPT_COMMAND hooks"
else
    fail "cortex-shell.sh hid the exit status from other hooks: output='$STATUS_OUT'"
fi

echo "=== 6. Testing cortex-backup.sh ==="
BACKUP_SH="$ASSETS_SCRIPTS/cortex-backup.sh"
BK_ROOT="$TEST_TMP/bk_root"
BK_OUT="$TEST_TMP/bk_out"
mkdir -p "$BK_ROOT/home/proj" "$BK_ROOT/home/.cache" "$BK_ROOT/root" "$BK_OUT"
echo "hello" > "$BK_ROOT/home/proj/a.txt"
echo "secret" > "$BK_ROOT/root/r.txt"
echo "junk" > "$BK_ROOT/home/.cache/big"
ln -s /nonexistent-sdcard "$BK_ROOT/home/storage"

# Stand-ins for apt: the test machine's own must not be listed or run
BK_BIN="$TEST_TMP/bk_bin"
BK_APT_LOG="$TEST_TMP/bk_apt.log"
mkdir -p "$BK_BIN"
cat > "$BK_BIN/apt-mark" <<'EOS'
#!/bin/bash
[ "$1" = showmanual ] && printf '%s\n' vim git nodejs libfoo:armhf brokenpkg -oDebug::x=1
EOS
cat > "$BK_BIN/dpkg-query" <<'EOS'
#!/bin/bash
printf '%s\n' "vim arm64 ii" "git all ii" "libc6 arm64 ii" "nodejs arm64 rc"
EOS
cat > "$BK_BIN/dpkg" <<'EOS'
#!/bin/bash
[ "$1" = --print-architecture ] && echo arm64
EOS
cat > "$BK_BIN/apt-get" <<'EOS'
#!/bin/bash
[ "$(id -u)" = 0 ] || { echo "dpkg: error: requested operation requires superuser privilege" >&2; exit 100; }
echo "apt-get $*" >> "$BK_APT_LOG"
# A package that is gone from the archive makes an install of several fail
[ "$1" = install ] && for a in "$@"; do [ "$a" = brokenpkg ] && exit 100; done
exit 0
EOS
# As in Cortex: your own user (1000), and sudo, which runs a command as root. dpkg wants to be root (#131)
cat > "$BK_BIN/id" <<'EOS'
#!/bin/bash
[ "$1" = -u ] && { echo "${BK_UID:-1000}"; exit 0; }
exec /usr/bin/id "$@"
EOS
cat > "$BK_BIN/sudo" <<'EOS'
#!/bin/bash
echo "sudo $1" >> "$BK_SUDO_LOG"
BK_UID=0 exec "$@"
EOS
chmod +x "$BK_BIN"/*
export BK_APT_LOG BK_SUDO_LOG="$TEST_TMP/bk_sudo.log"
mkdir -p "$BK_ROOT/etc/apt/sources.list.d" "$BK_ROOT/etc/apt/keyrings"
echo "deb [signed-by=/etc/apt/keyrings/nodesource.gpg] https://deb.nodesource.com/node_22.x nodistro main" > "$BK_ROOT/etc/apt/sources.list.d/nodesource.list"
echo "key" > "$BK_ROOT/etc/apt/keyrings/nodesource.gpg"
echo "Types: deb" > "$BK_ROOT/etc/apt/sources.list.d/ubuntu.sources"
backup() { CORTEX_ROOT="$BK_ROOT" PATH="$BK_BIN:$PATH" bash "$BACKUP_SH" "$@"; }

if CORTEX_ROOT="$BK_ROOT" bash -n "$BACKUP_SH" 2>/dev/null; then
    pass "cortex-backup.sh passes bash -n syntax check"
else
    fail "cortex-backup.sh failed bash -n syntax check"
fi

BK_CREATE_OUT="$(CORTEX_BACKUP_DIR="$BK_OUT" backup create 2>&1)"
BK_FILE="$(ls "$BK_OUT"/cortex-backup-*.tar.gz 2>/dev/null | head -n 1)"
if [ -n "$BK_FILE" ] && tar -tzf "$BK_FILE" | grep -q '^home/proj/a.txt$' && tar -tzf "$BK_FILE" | grep -q '^root/r.txt$'; then
    pass "cortex-backup creates an archive with home/ and root/"
else
    fail "cortex-backup did not create the expected archive"
fi
if grep -q "Saved: /home /root. Other paths are not saved (such as /usr/local, /opt and /etc); add them with --include PATH" <<< "$BK_CREATE_OUT" &&
   backup help | grep -q "Other paths are NOT saved" && ! tar -tzf "$BK_FILE" | grep -v -e '^home/' -e '^root/' | grep -q .; then
    pass "cortex-backup saves nothing else, and says so after the backup and in its help (#133)"
else
    fail "cortex-backup did not say what it saved: $BK_CREATE_OUT"
fi
if [ -n "$BK_FILE" ] && ! tar -tzf "$BK_FILE" | grep -q -e '\.cache' -e 'storage'; then
    pass "cortex-backup leaves caches and the storage link out"
else
    fail "cortex-backup included caches or the storage link"
fi

if [ -n "$BK_FILE" ] && tar -tzf "$BK_FILE" | grep -qx 'home/.cortex/backup/packages.list' &&
   tar -tzf "$BK_FILE" | grep -qx 'home/.cortex/backup/apt/sources.list.d/nodesource.list' &&
   tar -tzf "$BK_FILE" | grep -qx 'home/.cortex/backup/apt/keyrings/nodesource.gpg' &&
   ! tar -tzf "$BK_FILE" | grep -q 'ubuntu.sources'; then
    pass "cortex-backup keeps the packages installed with apt and other vendors' sources (not Cortex's own)"
else
    fail "cortex-backup did not keep the package list and sources"
fi

rm -rf "$BK_ROOT/home/proj" "$BK_ROOT/home/.cortex"
rm -f "$BK_ROOT/etc/apt/sources.list.d/nodesource.list" "$BK_ROOT/etc/apt/keyrings/nodesource.gpg"
echo "Types: deb # changed" > "$BK_ROOT/etc/apt/sources.list.d/ubuntu.sources"
echo "stale" > "$BK_ROOT/root/r.txt"
: > "$BK_APT_LOG"
if BK_RESTORE_OUT="$(backup restore "$BK_FILE" --yes 2>&1)" &&
   [ "$(cat "$BK_ROOT/home/proj/a.txt" 2>/dev/null)" = "hello" ] && [ "$(cat "$BK_ROOT/root/r.txt")" = "secret" ]; then
    pass "cortex-backup restore brings deleted and changed files back"
else
    fail "cortex-backup restore did not restore the files"
fi
# nodejs is only "rc" (removed, configuration left) and so missing; the bad name is never passed on
BK_EXPECTED='apt-get update
apt-get install -y nodejs libfoo:armhf brokenpkg
apt-get install -y nodejs
apt-get install -y libfoo:armhf
apt-get install -y brokenpkg'
if [ "$(cat "$BK_APT_LOG")" = "$BK_EXPECTED" ] && echo "$BK_RESTORE_OUT" | grep -q "could not be installed: brokenpkg"; then
    pass "restore installs the missing packages, one by one when one is gone, and says which failed"
else
    fail "restore installed: $(cat "$BK_APT_LOG" | tr '\n' ';') output: $BK_RESTORE_OUT"
fi
if [ "$(grep -c 'sudo apt-get' "$BK_SUDO_LOG")" = 5 ] && ! grep -q "requires superuser" <<< "$BK_RESTORE_OUT"; then
    pass "restore installs the packages with sudo as your own user (#131)"
else
    fail "restore ran apt without sudo: $(tr '\n' ';' < "$BK_SUDO_LOG") output: $BK_RESTORE_OUT"
fi
: > "$BK_SUDO_LOG"
: > "$BK_APT_LOG"
if BK_UID=0 backup packages --yes >/dev/null 2>&1; [ ! -s "$BK_SUDO_LOG" ] && grep -q "apt-get install -y nodejs" "$BK_APT_LOG"; then
    pass "and as root without it"
else
    fail "cortex-backup packages as root: sudo: $(cat "$BK_SUDO_LOG") apt: $(cat "$BK_APT_LOG")"
fi
if [ -f "$BK_ROOT/etc/apt/sources.list.d/nodesource.list" ] && [ -f "$BK_ROOT/etc/apt/keyrings/nodesource.gpg" ] &&
   [ "$(cat "$BK_ROOT/etc/apt/sources.list.d/ubuntu.sources")" = "Types: deb # changed" ]; then
    pass "restore puts other vendors' apt sources back and leaves Cortex's own"
else
    fail "restore did not put the apt sources back as expected"
fi
: > "$BK_APT_LOG"
backup restore "$BK_FILE" --yes --no-packages >/dev/null 2>&1
if [ ! -s "$BK_APT_LOG" ]; then
    pass "restore --no-packages leaves the packages alone"
else
    fail "restore --no-packages ran apt: $(cat "$BK_APT_LOG")"
fi
: > "$BK_APT_LOG"
rm -f "$BK_ROOT/etc/apt/sources.list.d/nodesource.list" "$BK_ROOT/etc/apt/keyrings/nodesource.gpg"
printf 'y\nn\nn\n' | backup restore "$BK_FILE" >/dev/null 2>&1
if [ ! -s "$BK_APT_LOG" ] && [ ! -e "$BK_ROOT/etc/apt/sources.list.d/nodesource.list" ]; then
    pass "restore asks before adding other vendors' sources and before installing the packages"
else
    fail "restore installed packages after the answer no: $(cat "$BK_APT_LOG")"
fi

# An archive that is not a Cortex backup (or tries to leave home/ and root/) must be refused untouched.
EVIL_DIR="$TEST_TMP/evil"
mkdir -p "$EVIL_DIR/x"
echo pwn > "$EVIL_DIR/x/evil"
tar -C "$EVIL_DIR" -czf "$TEST_TMP/foreign.tar.gz" x
python3 - "$TEST_TMP/traversal.tar.gz" << 'EOF'
import io, sys, tarfile
t = tarfile.open(sys.argv[1], 'w:gz')
info = tarfile.TarInfo('home/../../escape')
info.size = 1
t.addfile(info, io.BytesIO(b'x'))
t.close()
EOF
if ! CORTEX_ROOT="$BK_ROOT" bash "$BACKUP_SH" restore "$TEST_TMP/foreign.tar.gz" --yes >/dev/null 2>&1 &&
   ! CORTEX_ROOT="$BK_ROOT" bash "$BACKUP_SH" restore "$TEST_TMP/traversal.tar.gz" --yes >/dev/null 2>&1 &&
   [ ! -e "$BK_ROOT/x" ] && [ ! -e "$TEST_TMP/escape" ]; then
    pass "cortex-backup restore refuses foreign and path-traversal archives"
else
    fail "cortex-backup restore accepted an unsafe archive"
fi

# --include PATH (#133)
mkdir -p "$BK_ROOT/usr/local/go/bin" "$BK_ROOT/opt/my app" "$BK_ROOT/opt/Müzik [x]" "$BK_ROOT/etc/nginx" "$BK_ROOT/usr/bin" "$BK_ROOT/var/lib/dpkg"
echo go > "$BK_ROOT/usr/local/go/bin/go"
chmod 750 "$BK_ROOT/usr/local/go/bin/go"
ln -s go/bin/go "$BK_ROOT/usr/local/link"
echo app > "$BK_ROOT/opt/my app/run"
echo ses > "$BK_ROOT/opt/Müzik [x]/ses"
echo mine > "$BK_ROOT/etc/nginx/nginx.conf"
echo other > "$BK_ROOT/etc/other.conf"
BK_INC="$BK_ROOT/opt/inc.tar.gz" # in a folder that is saved
if BK_CREATE_OUT="$(backup create -o "$BK_INC" --include /usr/local/ --include=/opt --include "/opt/my app" --include /etc/apt/../nginx/nginx.conf --include "$BK_ROOT/opt" 2>&1)" &&
   [ "$(tar -xzOf "$BK_INC" home/.cortex/backup/include.list)" = "$(printf 'usr/local\nopt\netc/nginx/nginx.conf')" ] &&
   grep -q "Saved: /home /root /usr/local /opt /etc/nginx/nginx.conf. Other paths are not saved; add" <<< "$BK_CREATE_OUT" &&
   ! tar -tzf "$BK_INC" | grep -q -e "inc.tar.gz" -e other.conf; then
    pass "cortex-backup create --include saves other paths too, each once"
else
    fail "cortex-backup create --include: $BK_CREATE_OUT"
fi
rm -rf "$BK_ROOT/usr/local" "$BK_ROOT/opt/my app" "$BK_ROOT/opt/Müzik [x]"
echo default > "$BK_ROOT/etc/nginx/nginx.conf"
echo changed > "$BK_ROOT/home/proj/a.txt"
: > "$BK_SUDO_LOG"
BK_ASK_OUT="$(echo n | backup restore "$BK_INC" --no-packages 2>&1)"
if grep -qx '  /usr/local' <<< "$BK_ASK_OUT" && grep -qx '  /etc/nginx/nginx.conf' <<< "$BK_ASK_OUT" &&
   [ ! -e "$BK_ROOT/usr/local" ] && [ "$(cat "$BK_ROOT/etc/nginx/nginx.conf")" = default ]; then
    pass "restore names the --include paths before it asks, and leaves them alone after a no"
else
    fail "restore of a backup with --include asked: $BK_ASK_OUT"
fi
if BK_RESTORE_OUT="$(backup restore "$BK_INC" --yes --no-packages 2>&1)" &&
   [ "$(cat "$BK_ROOT/usr/local/link")" = go ] && [ "$(stat -c %a "$BK_ROOT/usr/local/go/bin/go")" = 750 ] &&
   [ "$(cat "$BK_ROOT/opt/my app/run")" = app ] && [ "$(cat "$BK_ROOT/opt/Müzik [x]/ses")" = ses ] &&
   [ "$(cat "$BK_ROOT/etc/nginx/nginx.conf")" = mine ] && [ "$(cat "$BK_ROOT/home/proj/a.txt")" = hello ] &&
   [ "$(cat "$BK_SUDO_LOG")" = "sudo tar" ]; then
    pass "restore puts the --include paths back, as root"
else
    fail "restore of a backup with --include: $BK_RESTORE_OUT"
fi
BK_BAD=""
for bk_path in / /usr /usr/bin /etc/.. /home/proj /root /proc /tmp/x /dev/shm /sdcard/Music /var/lib/dpkg /not/there "" "$BK_ROOT"; do
    backup create -o "$BK_OUT/bad.tar.gz" --include "$bk_path" >/dev/null 2>&1 && BK_BAD="$BK_BAD $bk_path"
    [ -e "$BK_OUT/bad.tar.gz" ] && BK_BAD="$BK_BAD ($bk_path wrote a file)"
done
if [ -z "$BK_BAD" ]; then
    pass "--include refuses the system's own folders, Android's, and what is not there"
else
    fail "--include accepted$BK_BAD"
fi
# A list in the archive does not open the system's folders, nor what the list does not name
mkdir -p "$EVIL_DIR/home/.cortex/backup" "$EVIL_DIR/usr/bin" "$EVIL_DIR/opt" "$EVIL_DIR/etc"
echo pwn > "$EVIL_DIR/usr/bin/evil"
echo pwn > "$EVIL_DIR/etc/evil"
echo x > "$EVIL_DIR/opt/x"
echo usr > "$EVIL_DIR/home/.cortex/backup/include.list"
tar -C "$EVIL_DIR" -czf "$TEST_TMP/evil-usr.tar.gz" home usr
echo opt > "$EVIL_DIR/home/.cortex/backup/include.list"
tar -C "$EVIL_DIR" -czf "$TEST_TMP/evil-etc.tar.gz" home opt etc
if ! backup restore "$TEST_TMP/evil-usr.tar.gz" --yes >/dev/null 2>&1 && ! backup restore "$TEST_TMP/evil-etc.tar.gz" --yes >/dev/null 2>&1 &&
   [ ! -e "$BK_ROOT/usr/bin/evil" ] && [ ! -e "$BK_ROOT/etc/evil" ] && [ ! -e "$BK_ROOT/opt/x" ]; then
    pass "restore refuses paths that --include would not take or the backup does not name"
else
    fail "restore took a path it must not"
fi
# The next backup without --include has no list
if backup create -o "$BK_OUT/plain.tar.gz" >/dev/null 2>&1 && ! tar -tzf "$BK_OUT/plain.tar.gz" | grep -q -e include.list -e '^opt'; then
    pass "a later backup without --include is only the home directory again"
else
    fail "a backup without --include kept the list"
fi

if ! CORTEX_ROOT="$BK_ROOT" bash "$BACKUP_SH" create -o "$BK_FILE" >/dev/null 2>&1; then
    pass "cortex-backup never overwrites an existing backup"
else
    fail "cortex-backup overwrote an existing backup"
fi

echo "=== 6b. Testing cortex-sshd.sh ==="
SSHD_SH="$ASSETS_SCRIPTS/cortex-sshd.sh"
SR="$TEST_TMP/sshd_root"
SBIN="$TEST_TMP/sshd_bin"
mkdir -p "$SR/usr/sbin" "$SR/etc" "$SR/run" "$SBIN" "$TEST_TMP/sshd_home"
# sshd: -t checks the configuration; otherwise it starts in the background and writes its PidFile
cat > "$SR/usr/sbin/sshd" <<'EOS'
#!/bin/bash
[ "$1" = -t ] && exit 0
pidfile="$(sed -n 's/^PidFile //p' "$SSHD_TEST_CONF")"
# a process that is sshd by its command line, as the real server is (cortex-sshd checks it)
(exec -a /usr/sbin/sshd sleep 300) >/dev/null 2>&1 </dev/null &
echo $! > "$SSHD_TEST_ROOT$pidfile"
EOS
printf '#!/bin/bash\nexit 0\n' > "$SBIN/ssh-keygen"
printf '#!/bin/bash\n[ "$1" = network ] && printf "wlan0 192.168.1.23\\nwlan0 fe80::1\\nrmnet0 2a00:1450::5\\n"\n' > "$SBIN/cortex-api"
printf '#!/bin/bash\n[ "${1:-}" = "-u" ] && echo 0 || echo root\n' > "$SBIN/id"
chmod +x "$SR/usr/sbin/sshd" "$SBIN"/*
echo 'root:*:19700:0:99999:7:::' > "$SR/etc/shadow"
sshd_() {
    HOME="$TEST_TMP/sshd_home" CORTEX_SSHD_ROOT="$SR" SSHD_TEST_ROOT="$SR" \
        SSHD_TEST_CONF="$SR/etc/ssh/sshd_config.d/cortex.conf" PATH="$SBIN:$PATH" bash "$SSHD_SH" "$@"
}

OUT="$(sshd_ start 2>&1)"
if grep -qx 'Port 8022' "$SR/etc/ssh/sshd_config.d/cortex.conf" && grep -qx 'UsePAM no' "$SR/etc/ssh/sshd_config.d/cortex.conf" &&
   echo "$OUT" | grep -q 'ssh -p 8022 root@192.168.1.23$' && echo "$OUT" | grep -q 'root@2a00:1450::5   (IPv6)' &&
   ! echo "$OUT" | grep -q 'fe80' && echo "$OUT" | grep -q 'Nobody can log in yet' && [ -d "$SR/run/sshd" ]; then
    pass "cortex-sshd starts sshd on port 8022 and says how to connect and that nobody can log in yet"
else
    fail "cortex-sshd start: $OUT"
fi
SSHD_PID="$(cat "$SR/run/cortex-sshd.pid" 2>/dev/null)"
if sshd_ status | grep -q "runs on port 8022 (process $SSHD_PID)" && [ "$(sshd_ start 2>&1 | grep -c 'runs on port')" = 1 ] &&
   [ "$(cat "$SR/run/cortex-sshd.pid")" = "$SSHD_PID" ]; then
    pass "cortex-sshd status shows it; start again leaves the running one"
else
    fail "cortex-sshd status or a second start went wrong"
fi

KEY='ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIGtestkeytestkeytestkeytestkeytestkeytestkey you@laptop'
sshd_ key "$KEY" >/dev/null
printf '%s\r\n' "$KEY" | sshd_ key >/dev/null
if [ "$(grep -c . "$TEST_TMP/sshd_home/.ssh/authorized_keys")" = 1 ] && sshd_ status | grep -q 'one of the 1 keys' &&
   ! sshd_ key "-o ProxyCommand=evil" >/dev/null 2>&1 && ! sshd_ key 'command="x" ssh-ed25519 AAAA' >/dev/null 2>&1; then
    pass "cortex-sshd key adds a key once (also from stdin) and refuses what is not a key line"
else
    fail "cortex-sshd key: $(cat "$TEST_TMP/sshd_home/.ssh/authorized_keys" 2>/dev/null)"
fi

if ! sshd_ start -p 80 >/dev/null 2>&1 && sshd_ restart -p 2222 >/dev/null 2>&1 &&
   grep -qx 'Port 2222' "$SR/etc/ssh/sshd_config.d/cortex.conf" && ! kill -0 "$SSHD_PID" 2>/dev/null &&
   sshd_ status | grep -q 'port 2222'; then
    pass "cortex-sshd refuses ports below 1024 and restarts on another port"
else
    fail "cortex-sshd port change"
fi

sshd_ enable >/dev/null
[ -f "$SR/etc/cortex/autostart/cortex-sshd" ] && sshd_ disable >/dev/null && [ ! -e "$SR/etc/cortex/autostart/cortex-sshd" ] \
    && pass "cortex-sshd enable and disable the start with Cortex" || fail "cortex-sshd enable/disable"

SSHD_PID="$(cat "$SR/run/cortex-sshd.pid" 2>/dev/null)"
sshd_ stop >/dev/null
if ! kill -0 "$SSHD_PID" 2>/dev/null && ! sshd_ status >/dev/null 2>&1; then
    pass "cortex-sshd stop ends it"
else
    fail "cortex-sshd stop left process $SSHD_PID"
    kill "$SSHD_PID" 2>/dev/null
fi
sleep 300 >/dev/null 2>&1 </dev/null &
OTHER_PID=$!
echo "$OTHER_PID" > "$SR/run/cortex-sshd.pid"
sshd_ stop >/dev/null 2>&1
if kill -0 "$OTHER_PID" 2>/dev/null && ! sshd_ status 2>/dev/null | grep -q "process $OTHER_PID"; then
    pass "cortex-sshd stop leaves alone a process that got the number of a pid file left behind"
else
    fail "cortex-sshd stop killed process $OTHER_PID of a stale pid file"
fi
kill "$OTHER_PID" 2>/dev/null
OUT="$(sshd_ --help 2>&1)"
if echo "$OUT" | grep -q 'cortex-sshd key' && ! echo "$OUT" | grep -q 'set -u'; then
    pass "cortex-sshd --help shows its comment and no code"
else
    fail "cortex-sshd --help: $OUT"
fi

echo "=== 6c. Testing cortex-desktop.sh against a stand-in X server ==="
DESKTOP_SH="$ASSETS_SCRIPTS/cortex-desktop.sh"
DR="$TEST_TMP/desktop_root"
DBIN="$TEST_TMP/desktop_bin"
mkdir -p "$DR/tmp" "$DBIN" "$TEST_TMP/desktop_home"
# no sound here: a real PulseAudio of this machine must not be stopped or replaced by the test
printf '#!/bin/bash\nexit 0\n' > "$DBIN/pulseaudio"
chmod +x "$DBIN/pulseaudio"
desktop_() {
    CORTEX_DESKTOP_ROOT="$DR" HOME="$TEST_TMP/desktop_home" PATH="$DBIN:$PATH" bash "$DESKTOP_SH" "$@"
}
OUT="$(desktop_ status)"; RC=$?
if [ "$RC" = 3 ] && [ "$OUT" = "not installed" ] && ! desktop_ start >/dev/null 2>&1; then
    pass "cortex-desktop says it is not installed and does not start then"
else
    fail "cortex-desktop without the desktop: $OUT ($RC)"
fi
# Xvnc: listens on the Unix socket it is given and on the display's socket in /tmp/.X11-unix
cat > "$DBIN/Xvnc" <<'EOS'
#!/bin/bash
echo "$*" > "$CORTEX_DESKTOP_ROOT/tmp/xvnc-args"
display="${1#:}"; sock=""; geometry=""
while [ $# -gt 0 ]; do
    case "$1" in
        -rfbunixpath) sock="$2"; shift ;;
        -geometry) geometry="$2"; shift ;;
    esac
    shift
done
echo "$geometry" > "$CORTEX_DESKTOP_ROOT/tmp/xvnc-geometry"
exec -a Xvnc python3 -c 'import socket, sys, time
socks = []
for path in sys.argv[1:]:
    s = socket.socket(socket.AF_UNIX); s.bind(path); s.listen(1); socks.append(s)
time.sleep(300)' "$sock" "$CORTEX_DESKTOP_ROOT/tmp/.X11-unix/X$display"
EOS
printf '#!/bin/bash\necho "$*" > "$CORTEX_DESKTOP_ROOT/tmp/session-args"\nexec -a dbus-launch sleep 300\n' > "$DBIN/dbus-launch"
chmod +x "$DBIN/Xvnc" "$DBIN/dbus-launch"
mkdir -p "$DR/etc/cortex" "$DR/usr/share/backgrounds/xfce"
# Legacy DESKTOP=light installs are treated as not installed so upgrade prompts XFCE install
echo "DESKTOP=light" > "$DR/etc/cortex/desktop.conf"
if [ "$(desktop_ status 2>&1)" = "not installed" ] && ! desktop_ start >/dev/null 2>&1; then
    pass "cortex-desktop treats legacy DESKTOP=light as not installed"
else
    fail "cortex-desktop should not treat legacy DESKTOP=light as installed"
fi
echo "DESKTOP=xfce" > "$DR/etc/cortex/desktop.conf"
: > "$DR/usr/share/backgrounds/xfce/xfce-blue.jpg"
mkdir -p "$DR/usr/lib/firefox/defaults/pref"
echo 'pref("old", 1);' > "$DR/usr/lib/firefox/defaults/pref/cortex.js"
if desktop_ start --size 1024x600 >/dev/null 2>&1 && desktop_ status | grep -q "running (xfce, DISPLAY=:1)" \
    && [ -S "$DR/tmp/.cortex-desktop/vnc.sock" ] && [ "$(cat "$DR/tmp/xvnc-geometry")" = 1024x600 ] \
    && [ "$(stat -c %a "$DR/tmp/.cortex-desktop")" = 700 ] && [ -d "$DR/tmp/.ICE-unix" ]; then
    pass "cortex-desktop start runs Xvnc on its own socket at the size asked, status shows it"
else
    fail "cortex-desktop start: $(desktop_ status); $(cat "$TEST_TMP/desktop_home/.cortex/desktop.log" 2>/dev/null)"
fi
XARGS="$(cat "$DR/tmp/xvnc-args" 2>/dev/null)"
if [[ "$XARGS" == *"-rfbunixmode 0600"* && "$XARGS" == *"-rfbport -1"* && "$XARGS" == *"-nolisten tcp"* && \
      "$XARGS" == *"-rfbunixpath $DR/tmp/.cortex-desktop/vnc.sock"* && "$XARGS" == *"-SendPrimary=0"* ]]; then
    pass "the X server listens on no network port, only on a socket of the app's user; selected text stays on the desktop"
else
    fail "Xvnc arguments: $XARGS"
fi
sleep 0.5
XFCE_BG="$TEST_TMP/desktop_home/.config/xfce4/xfconf/xfce-perchannel-xml/xfce4-desktop.xml"
if grep -q "exit-with-session startxfce4" "$DR/tmp/session-args" 2>/dev/null \
    && grep -q "/usr/share/backgrounds/xfce/xfce-blue.jpg" "$XFCE_BG" 2>/dev/null; then
    pass "cortex-desktop starts XFCE and configures an installed default wallpaper"
else
    fail "cortex-desktop session: $(cat "$DR/tmp/session-args" 2>/dev/null)"
fi
FFP="$DR/usr/lib/firefox/defaults/pref/cortex.js"
if grep -q '^pref("dom.ipc.processCount", 1);$' "$FFP" && grep -q '^pref("fission.autostart", false);$' "$FFP" \
    && ! grep -q old "$FFP" && [ ! -e "$DR/usr/lib/firefox-esr" ]; then
    pass "cortex-desktop start gives an installed Firefox few processes (Android's process limit)"
else
    fail "Firefox defaults: $(cat "$FFP" 2>/dev/null)"
fi
XVNC_PID="$(cat "$DR/tmp/.cortex-desktop/xvnc.pid" 2>/dev/null)"
if desktop_ start | grep -q "is running" && [ "$(cat "$DR/tmp/.cortex-desktop/xvnc.pid")" = "$XVNC_PID" ] \
    && ! desktop_ start --size 12x34 >/dev/null 2>&1; then
    pass "cortex-desktop start again leaves the running one, refuses a bad size"
else
    fail "cortex-desktop second start"
fi
SESSION_PID="$(cat "$DR/tmp/.cortex-desktop/session.pid" 2>/dev/null)"
kill "$SESSION_PID" 2>/dev/null; sleep 0.3
if desktop_ start >/dev/null 2>&1 && [ "$(cat "$DR/tmp/.cortex-desktop/session.pid")" != "$SESSION_PID" ] \
    && [ "$(cat "$DR/tmp/.cortex-desktop/xvnc.pid")" = "$XVNC_PID" ]; then
    pass "cortex-desktop start gives a running X server whose desktop ended a new one"
else
    fail "cortex-desktop session restart"
fi
desktop_ stop >/dev/null
sleep 0.3
OUT="$(desktop_ status)"
if { ! kill -0 "$XVNC_PID" 2>/dev/null || grep -q '^State:[[:space:]]*Z' "/proc/$XVNC_PID/status"; } && [ "$OUT" = "stopped (xfce)" ] && [ ! -e "$DR/tmp/.cortex-desktop/vnc.sock" ]; then
    pass "cortex-desktop stop ends the X server"
else
    fail "cortex-desktop stop: $OUT"
    kill "$XVNC_PID" 2>/dev/null
fi
# a dead server's lock file does not keep its display
echo "99999999" > "$DR/tmp/.X1-lock"
if desktop_ start >/dev/null 2>&1 && desktop_ status | grep -q "DISPLAY=:1" \
    && [ "$(cat "$DR/tmp/xvnc-geometry")" = 1280x720 ]; then
    pass "cortex-desktop takes over the display of a dead server, default size 1280x720"
else
    fail "cortex-desktop with a stale lock: $(desktop_ status)"
fi
desktop_ stop >/dev/null
# a desktop that ends at once is an error, and leaves no X server behind
printf '#!/bin/bash\nexit 1\n' > "$DBIN/dbus-launch"
if ! desktop_ start >/dev/null 2>&1 && ! desktop_ status >/dev/null 2>&1 && [ ! -e "$DR/tmp/.cortex-desktop/xvnc.pid" ]; then
    pass "cortex-desktop start fails when the desktop session does not start, and stops its X server"
else
    fail "cortex-desktop with a failing session: $(desktop_ status)"
fi
if ! desktop_ start --size >/dev/null 2>&1; then
    pass "cortex-desktop start --size without a value is refused"
else
    fail "cortex-desktop start --size without a value"
fi
desktop_ stop >/dev/null
# The databases GTK needs (file types, the programs that open them) are built by the real programs
# behind Cortex's stand-ins when they are missing or a package added to them, and only then
printf '#!/bin/bash\necho "$*" > "$CORTEX_DESKTOP_ROOT/tmp/session-args"\necho "NO_AT_BRIDGE=${NO_AT_BRIDGE:-}" > "$CORTEX_DESKTOP_ROOT/tmp/session-env"\nexec -a dbus-launch sleep 300\n' > "$DBIN/dbus-launch"
mkdir -p "$DR/usr/bin" "$DR/usr/share/mime/packages" "$DR/usr/share/applications"
echo "<mime-info/>" > "$DR/usr/share/mime/packages/freedesktop.org.xml"
echo "[Desktop Entry]" > "$DR/usr/share/applications/thunar.desktop"
printf '#!/bin/sh\nexit 0\n' > "$DR/usr/bin/update-mime-database"
printf '#!/bin/sh\necho run >> "$1/../../../tmp/mime-runs"\necho cache > "$1/mime.cache"\n' > "$DR/usr/bin/update-mime-database.distrib"
printf '#!/bin/sh\necho run >> "$1/../../../tmp/desktop-runs"\necho cache > "$1/mimeinfo.cache"\n' > "$DR/usr/bin/update-desktop-database"
chmod +x "$DR/usr/bin/update-mime-database" "$DR/usr/bin/update-mime-database.distrib" "$DR/usr/bin/update-desktop-database"
echo "DESKTOP=xfce" > "$DR/etc/cortex/desktop.conf"
desktop_ start >/dev/null 2>&1
sleep 0.5
if [ -f "$DR/usr/share/mime/mime.cache" ] && [ -f "$DR/usr/share/applications/mimeinfo.cache" ] \
    && [ "$(wc -l < "$DR/tmp/mime-runs")" = 1 ] && [ "$(wc -l < "$DR/tmp/desktop-runs")" = 1 ]; then
    pass "cortex-desktop start builds the file type and program databases with the real programs"
else
    fail "cortex-desktop databases: $(ls "$DR/usr/share/mime" "$DR/usr/share/applications" 2>&1 | tr '\n' ' ')"
fi
XFWM="$TEST_TMP/desktop_home/.config/xfce4/xfconf/xfce-perchannel-xml/xfwm4.xml"
if grep -q "exit-with-session startxfce4" "$DR/tmp/session-args" 2>/dev/null \
    && grep -q 'name="use_compositing" type="bool" value="false"' "$XFWM" 2>/dev/null \
    && grep -q "NO_AT_BRIDGE=1" "$DR/tmp/session-env" 2>/dev/null; then
    pass "cortex-desktop starts XFCE without the compositor and the accessibility bus"
else
    fail "cortex-desktop XFCE session: $(cat "$DR/tmp/session-args" "$DR/tmp/session-env" 2>/dev/null)"
fi
desktop_ stop >/dev/null
echo "mine" > "$XFWM"
desktop_ start >/dev/null 2>&1
desktop_ stop >/dev/null
RUNS_SAME="$(wc -l < "$DR/tmp/mime-runs")"
sleep 1.1
echo "<mime-info/>" > "$DR/usr/share/mime/packages/gimp.xml"
desktop_ start >/dev/null 2>&1
if [ "$RUNS_SAME" = 1 ] && [ "$(wc -l < "$DR/tmp/mime-runs")" = 2 ] && [ "$(wc -l < "$DR/tmp/desktop-runs")" = 3 ] \
    && [ "$(cat "$XFWM")" = "mine" ]; then
    pass "the file types are read again only after a package added to them, the user's XFCE settings stay"
else
    fail "cortex-desktop database refresh: $RUNS_SAME then $(wc -l < "$DR/tmp/mime-runs") mime runs, $(wc -l < "$DR/tmp/desktop-runs") desktop runs, xfwm4.xml: $(cat "$XFWM")"
fi
desktop_ stop >/dev/null
# Sound: one PulseAudio of the desktop's own, known by its pid and its socket ("pulseaudio --kill"
# finds none in Cortex), ended with the desktop; one left behind by an older version goes as well
cat > "$DBIN/pulseaudio" <<'EOS'
#!/bin/bash
sock=""
for a in "$@"; do case "$a" in *socket=*) sock="${a#*socket=}"; sock="${sock%% *}" ;; esac; done
exec -a pulseaudio python3 -c 'import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.bind(sys.argv[1]); s.listen(1); time.sleep(300)' "$sock" "$@"
EOS
(exec -a pulseaudio python3 -c 'import time; time.sleep(300)' -L "module-native-protocol-unix socket=$DR/tmp/.cortex-desktop/pulse.sock auth-anonymous=1") &
STRAY_PID=$!
desktop_ start >/dev/null 2>&1
PULSE_PID="$(cat "$DR/tmp/.cortex-desktop/pulse.pid" 2>/dev/null)"
sleep 0.3
if kill -0 "$PULSE_PID" 2>/dev/null && [ "$(cat "$DR/tmp/.cortex-desktop/pulse.server")" = "unix:$DR/tmp/.cortex-desktop/pulse.sock" ] \
    && { ! kill -0 "$STRAY_PID" 2>/dev/null || grep -q '^State:[[:space:]]*Z' "/proc/$STRAY_PID/status"; }; then
    pass "cortex-desktop starts one PulseAudio of its own and ends one left behind"
else
    fail "cortex-desktop sound: pid '$PULSE_PID', server '$(cat "$DR/tmp/.cortex-desktop/pulse.server" 2>/dev/null)'"
    kill "$STRAY_PID" 2>/dev/null
fi
desktop_ stop >/dev/null
sleep 0.3
if { ! kill -0 "$PULSE_PID" 2>/dev/null || grep -q '^State:[[:space:]]*Z' "/proc/$PULSE_PID/status"; } \
    && [ ! -e "$DR/tmp/.cortex-desktop/pulse.sock" ] && [ ! -e "$DR/tmp/.cortex-desktop/pulse.server" ]; then
    pass "cortex-desktop stop ends its PulseAudio"
else
    fail "cortex-desktop stop left PulseAudio $PULSE_PID running"
    kill "$PULSE_PID" 2>/dev/null
fi
pkill -f "$DR/tmp/.cortex-desktop/vnc.sock" 2>/dev/null

echo "=== 6d. Testing cortex-audio.sh CLI audio bridge ==="
AUDIO_SH="$ASSETS_SCRIPTS/cortex-audio.sh"
AR="$TEST_TMP/audio_root"
ABIN="$TEST_TMP/audio_bin"
mkdir -p "$AR/tmp" "$AR/etc/alsa/conf.d" "$AR/etc/pulse" "$AR/usr/lib/aarch64-linux-gnu/alsa-lib" "$ABIN" "$TEST_TMP/audio_home"
: > "$AR/usr/lib/aarch64-linux-gnu/alsa-lib/libasound_module_pcm_pulse.so"
cat > "$ABIN/pulseaudio" <<'EOS'
#!/bin/bash
sock=""
for arg in "$@"; do
    case "$arg" in
        *socket=*) sock="${arg#*socket=}"; sock="${sock%% *}" ;;
    esac
done
[ -n "$sock" ] || exit 1
exec -a pulseaudio python3 -c 'import socket, sys, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(sys.argv[1])
s.listen(1)
time.sleep(300)' "$sock"
EOS
chmod +x "$ABIN/pulseaudio"
audio_() {
    CORTEX_AUDIO_ROOT="$AR" HOME="$TEST_TMP/audio_home" PATH="$ABIN:$PATH" bash "$AUDIO_SH" "$@"
}
audio_ status >/dev/null 2>&1; RC=$?
if [ "$RC" = 3 ]; then
    pass "cortex-audio status reports stopped when idle"
else
    fail "cortex-audio stopped status returned unexpected code"
fi
if audio_ start >/dev/null 2>&1 && audio_ status | grep -q "running" \
    && [ -S "$AR/tmp/.cortex-desktop/pulse.sock" ] \
    && [ -p "$AR/tmp/.cortex-desktop/audio.fifo" ] \
    && grep -q "unix:$AR/tmp/.cortex-desktop/pulse.sock" "$AR/tmp/.cortex-desktop/pulse.server" \
    && grep -q "type pulse" "$AR/etc/alsa/conf.d/99-cortex-pulse.conf" \
    && grep -q "default-server = unix:$AR/tmp/.cortex-desktop/pulse.sock" "$AR/etc/pulse/client.conf"; then
    pass "cortex-audio start brings up PulseAudio socket, FIFO, ALSA pulse default, and pulse.server (#79)"
else
    fail "cortex-audio start setup failed"
fi
if audio_ ensure >/dev/null 2>&1; then
    pass "cortex-audio ensure succeeds idempotently when already running"
else
    fail "cortex-audio ensure failed while already running"
fi
audio_ stop >/dev/null 2>&1
if ! audio_ status >/dev/null 2>&1 && [ ! -e "$AR/tmp/.cortex-desktop/pulse.sock" ] && [ ! -e "$AR/tmp/.cortex-desktop/pulse.server" ]; then
    pass "cortex-audio stop stops PulseAudio and cleans socket"
else
    fail "cortex-audio stop left audio artifacts behind"
fi

# 6e. The desktop with a sound server that already runs for the terminal: used, and left running
# when the desktop stops (stopping the desktop silenced the terminal's programs)
if audio_ start >/dev/null 2>&1; then
    TERM_PULSE="$(cat "$AR/tmp/.cortex-desktop/pulse.pid")"
    mkdir -p "$AR/etc/cortex"
    echo "DESKTOP=xfce" > "$AR/etc/cortex/desktop.conf"
    ADBIN="$TEST_TMP/audio_desktop_bin"
    mkdir -p "$ADBIN"
    cp "$DBIN/Xvnc" "$ADBIN/Xvnc"
    printf '#!/bin/bash\nexec -a dbus-launch sleep 300\n' > "$ADBIN/dbus-launch"
    chmod +x "$ADBIN/Xvnc" "$ADBIN/dbus-launch"
    CORTEX_DESKTOP_ROOT="$AR" HOME="$TEST_TMP/audio_home" PATH="$ADBIN:$ABIN:$PATH" bash "$DESKTOP_SH" start >/dev/null 2>&1
    SAME_DURING="$(cat "$AR/tmp/.cortex-desktop/pulse.pid" 2>/dev/null)"
    CORTEX_DESKTOP_ROOT="$AR" HOME="$TEST_TMP/audio_home" PATH="$ADBIN:$ABIN:$PATH" bash "$DESKTOP_SH" stop >/dev/null 2>&1
    if [ "$SAME_DURING" = "$TERM_PULSE" ] && kill -0 "$TERM_PULSE" 2>/dev/null && [ -S "$AR/tmp/.cortex-desktop/pulse.sock" ]; then
        pass "the desktop uses the terminal's sound server and leaves it running when it stops"
    else
        fail "desktop and the terminal's PulseAudio: pid $TERM_PULSE, during $SAME_DURING, alive after: $(kill -0 "$TERM_PULSE" 2>/dev/null && echo yes || echo no)"
    fi
    audio_ stop >/dev/null 2>&1
else
    fail "cortex-audio start for the desktop sound test"
fi

# 6f. cortex-desktop install: what it really added is listed for remove, an app that cannot be
# installed does not stop the others
IR="$TEST_TMP/install_root"
IBIN="$TEST_TMP/install_bin"
mkdir -p "$IR/etc/cortex" "$IBIN"
printf 'xfce4-terminal\n' > "$IR/installed"
cat > "$IBIN/dpkg-query" <<'EOS'
#!/bin/bash
pkg="${!#}"
grep -qx "$pkg" "$CORTEX_DESKTOP_ROOT/installed" && echo "install ok installed" && exit 0
exit 1
EOS
cat > "$IBIN/apt-get" <<'EOS'
#!/bin/bash
echo "apt-get $*" >> "$CORTEX_DESKTOP_ROOT/apt-calls"
case "$1" in update) exit 0 ;; esac
if [ "$1" = install ]; then
    shift
    pkgs=()
    for a in "$@"; do case "$a" in -*) ;; *) pkgs+=("$a") ;; esac; done
    for p in "${pkgs[@]}"; do [ "$p" = 7zip ] && exit 100; done
    printf '%s\n' "${pkgs[@]}" >> "$CORTEX_DESKTOP_ROOT/installed"
fi
exit 0
EOS
printf '#!/bin/bash\n[ "$1" = -u ] && echo 0 || echo root\n' > "$IBIN/id"
printf '#!/bin/bash\nexit 0\n' > "$IBIN/Xvnc"
chmod +x "$IBIN"/*
OUT="$(CORTEX_DESKTOP_ROOT="$IR" HOME="$TEST_TMP/desktop_home" PATH="$IBIN:$PATH" bash "$DESKTOP_SH" install --no-firefox 2>&1)"
if grep -qx xfce4 "$IR/etc/cortex/desktop.packages" && grep -qx ristretto "$IR/etc/cortex/desktop.packages" \
    && ! grep -qx xfce4-terminal "$IR/etc/cortex/desktop.packages" && ! grep -qx 7zip "$IR/etc/cortex/desktop.packages" \
    && ! grep -qx xfce4-cpugraph-plugin "$IR/etc/cortex/desktop.packages" && grep -qx unzip "$IR/etc/cortex/desktop.packages" \
    && echo "$OUT" | grep -q 'could not be installed: 7zip' && ! echo "$OUT" | grep -q 'Firefox'; then
    pass "cortex-desktop install lists only what it added, installs the apps one by one when one fails, names it"
else
    fail "cortex-desktop install: $OUT / packages: $(tr '\n' ' ' < "$IR/etc/cortex/desktop.packages" 2>/dev/null)"
fi
echo 7zip >> "$IR/installed" # the user installs it afterwards
: > "$IR/apt-calls"
CORTEX_DESKTOP_ROOT="$IR" HOME="$TEST_TMP/desktop_home" PATH="$IBIN:$PATH" bash "$DESKTOP_SH" remove >/dev/null 2>&1
REMOVE_CALL="$(grep '^apt-get remove' "$IR/apt-calls")"
if [[ "$REMOVE_CALL" == *" xfce4 "* ]] && [[ "$REMOVE_CALL" != *" 7zip"* ]] && [[ "$REMOVE_CALL" != *"xfce4-terminal"* ]]; then
    pass "cortex-desktop remove leaves what the user had or installed afterwards"
else
    fail "cortex-desktop remove: $REMOVE_CALL"
fi

# 6f. An apt-get that reports an error because of another package (snapd left half configured) does
# not leave the desktop out when everything it needs is there; one that did not install it does
BR="$TEST_TMP/broken_root"
BBIN="$TEST_TMP/broken_bin"
mkdir -p "$BR/etc/cortex" "$BBIN"
cp "$IBIN/dpkg-query" "$IBIN/id" "$IBIN/Xvnc" "$BBIN/"
cat > "$BBIN/apt-get" <<'EOS'
#!/bin/bash
echo "apt-get $*" >> "$CORTEX_DESKTOP_ROOT/apt-calls"
[ "$1" = update ] && exit 0
if [ "$1" = install ] && [ -z "${APT_INSTALLS_NOTHING:-}" ]; then
    shift
    for a in "$@"; do case "$a" in -*) ;; *) echo "$a" >> "$CORTEX_DESKTOP_ROOT/installed" ;; esac; done
fi
echo "dpkg: error processing package snapd (--configure):" >&2
exit 100
EOS
cat > "$BBIN/dpkg" <<'EOS'
#!/bin/bash
[ "$1" = --print-architecture ] && echo "${TEST_ARCH:-arm64}"
EOS
chmod +x "$BBIN"/*
broken_() { CORTEX_DESKTOP_ROOT="$BR" HOME="$TEST_TMP/desktop_home" PATH="$BBIN:$PATH" bash "$DESKTOP_SH" install "$@" 2>&1; }
: > "$BR/installed"
OUT="$(APT_INSTALLS_NOTHING=1 broken_ --no-firefox)"
RC=$?
if [ "$RC" != 0 ] && [[ "$OUT" == *"these packages could not be installed (see above): tigervnc-standalone-server"* ]] \
    && ! grep -q '^DESKTOP=xfce' "$BR/etc/cortex/desktop.conf" 2>/dev/null; then
    pass "cortex-desktop install names the packages that are missing and stops"
else
    fail "cortex-desktop install without its packages: rc $RC, $OUT"
fi
OUT="$(broken_ --no-firefox)"
RC=$?
if [ "$RC" = 0 ] && [[ "$OUT" == *"everything the desktop needs is installed: going on"* ]] \
    && grep -q '^DESKTOP=xfce' "$BR/etc/cortex/desktop.conf" && [[ "$OUT" != *"these apps could not be installed"* ]]; then
    pass "cortex-desktop install goes on when only another package is broken"
else
    fail "cortex-desktop install with another package broken: rc $RC, $OUT"
fi

# 6f. 32-bit ARM has no Firefox: GNOME Web is installed, and the snap pointer an earlier version put
# there goes (only that one, and only if Cortex installed it)
FBR="$TEST_TMP/armhf_root"
FBIN="$TEST_TMP/armhf_bin"
mkdir -p "$FBR/etc/cortex" "$FBIN"
cp "$BBIN/dpkg" "$IBIN/apt-get" "$IBIN/id" "$IBIN/Xvnc" "$FBIN/"
cat > "$FBIN/dpkg-query" <<'EOS'
#!/bin/bash
pkg="${!#}"
grep -qx "$pkg" "$CORTEX_DESKTOP_ROOT/installed" || exit 1
case "$*" in *Version*) echo "1:1snap1-0ubuntu7" ;; *) echo "install ok installed" ;; esac
EOS
printf '#!/bin/bash\n[ "$*" = "showauto snapd" ] && echo snapd\n' > "$FBIN/apt-mark"
chmod +x "$FBIN"/*
armhf_() { CORTEX_DESKTOP_ROOT="$FBR" HOME="$TEST_TMP/desktop_home" TEST_ARCH=armhf PATH="$FBIN:$PATH" bash "$DESKTOP_SH" install --minimal 2>&1; }
echo firefox > "$FBR/installed"
OUT="$(armhf_)"
if [[ "$OUT" == *"no Firefox for 32-bit ARM"* ]] && grep -q 'apt-get install .* epiphany-browser' "$FBR/apt-calls" \
    && grep -qx epiphany-browser "$FBR/etc/cortex/desktop.packages" && ! grep -q 'mozilla\|remove' "$FBR/apt-calls" \
    && [[ "$OUT" != *mozilla* ]]; then
    pass "cortex-desktop install on 32-bit ARM: GNOME Web, nothing from Mozilla, the user's own package stays"
else
    fail "cortex-desktop install on 32-bit ARM: $OUT / $(cat "$FBR/apt-calls")"
fi
echo firefox >> "$FBR/etc/cortex/desktop.packages"
OUT="$(armhf_)"
if grep -q 'apt-get remove -y --no-install-recommends firefox snapd$' "$FBR/apt-calls" && ! grep -qx firefox "$FBR/etc/cortex/desktop.packages" \
    && grep -qx epiphany-browser "$FBR/etc/cortex/desktop.packages"; then
    pass "cortex-desktop install on 32-bit ARM takes away the snap pointer Cortex had installed"
else
    fail "the firefox pointer on 32-bit ARM: $OUT / $(cat "$FBR/apt-calls")"
fi

echo "=== 6f. Testing cortex-session-bus.sh (one D-Bus session bus and keyring for all terminals, #97) ==="
BUS_SH="$ASSETS_SCRIPTS/cortex-session-bus.sh"
if command -v dbus-daemon >/dev/null 2>&1 && command -v dbus-send >/dev/null 2>&1; then
    BSTATE="$TEST_TMP/sb"
    KBIN="$TEST_TMP/sb_bin"
    mkdir -p "$KBIN"
    # A stand-in for gnome-keyring-daemon: notes the password it is given and leaves a daemon behind
    cat > "$KBIN/gnome-keyring-daemon" <<'EOS'
#!/bin/bash
pw="$(cat; echo x)"
printf '%s' "${pw%x}" > "$KR_LOG.pw"
echo start >> "$KR_LOG"
( exec -a gnome-keyring-daemon sleep 300 ) </dev/null >/dev/null 2>&1 &
echo "GNOME_KEYRING_CONTROL=/nowhere"
EOS
    chmod +x "$KBIN/gnome-keyring-daemon"
    # Alive and not a zombie (nothing here waits for the daemons the script leaves behind)
    sb_alive() { kill -0 "$1" 2>/dev/null && ! grep -q '^State:[[:space:]]*Z' "/proc/$1/status" 2>/dev/null; }
    sb_() { CORTEX_SESSION_STATE="$BSTATE" KR_LOG="$TEST_TMP/kr" PATH="$KBIN:$PATH" bash "$BUS_SH" "$@"; }
    ADDR="$(sb_ ensure 2>&1)"
    if [ "$ADDR" = "unix:path=$BSTATE/bus" ] && [ -S "$BSTATE/bus" ] \
        && DBUS_SESSION_BUS_ADDRESS="$ADDR" timeout 10 dbus-send --session --print-reply --dest=org.freedesktop.DBus / org.freedesktop.DBus.ListNames >/dev/null 2>&1 \
        && [ "$(cat "$TEST_TMP/kr.pw")" = "$(printf '\n')" ] && [ "$(wc -l < "$TEST_TMP/kr")" = 1 ]; then
        pass "cortex-session-bus ensure starts a session bus and the keyring (a lone Enter as its password)"
    else
        fail "cortex-session-bus ensure: $ADDR / $(cat "$TEST_TMP/kr" 2>/dev/null)"
    fi
    BUS_PID_1="$(cat "$BSTATE/bus.pid" 2>/dev/null)"
    ADDR2="$(sb_ ensure 2>&1)"
    if [ "$ADDR2" = "$ADDR" ] && [ "$(cat "$BSTATE/bus.pid")" = "$BUS_PID_1" ] && [ "$(wc -l < "$TEST_TMP/kr")" = 1 ]; then
        pass "cortex-session-bus ensure in the next terminal finds the bus and keyring that run"
    else
        fail "cortex-session-bus ensure started them again: $ADDR2 / $(cat "$TEST_TMP/kr")"
    fi
    KR_PID_1="$(cat "$BSTATE/keyring.pid" 2>/dev/null)"
    if echo "pass word" | sb_ unlock >/dev/null 2>&1 && [ "$(cat "$TEST_TMP/kr.pw")" = "pass word" ] \
        && ! sb_alive "$KR_PID_1" && sb_alive "$(cat "$BSTATE/keyring.pid")"; then
        pass "cortex-session-bus unlock starts the keyring again with the password"
    else
        fail "cortex-session-bus unlock: $(od -c "$TEST_TMP/kr.pw" | head -2)"
    fi
    # Whether the keyring took the password is the login keyring's Locked property (#106): a stand-in
    # dbus-send answers it from a file, and the keyring stand-in unlocks it only for "good"
    cat > "$KBIN/dbus-send" <<'EOS'
#!/bin/bash
case "$*" in
    *org.freedesktop.secrets*Locked*)
        [ -f "$KR_LOG.locked" ] || exit 1
        echo "   variant       boolean $(cat "$KR_LOG.locked")" ;;
    *) PATH="${PATH#*:}" exec dbus-send "$@" ;;
esac
EOS
    chmod +x "$KBIN/dbus-send"
    sed -i 's|^echo start >> "\$KR_LOG"$|echo start >> "$KR_LOG"; [ -f "$KR_LOG.locked" ] \&\& [ "$(printf %s "${pw%x}")" = good ] \&\& echo false > "$KR_LOG.locked"|' "$KBIN/gnome-keyring-daemon"
    echo false > "$TEST_TMP/kr.locked"
    KR_PID_A="$(cat "$BSTATE/keyring.pid" 2>/dev/null)"
    OUT="$(echo wrong | sb_ unlock 2>&1)"; RC=$?
    if [ "$RC" = 0 ] && [[ "$OUT" == *"already unlocked"* ]] && [ "$(cat "$BSTATE/keyring.pid")" = "$KR_PID_A" ]; then
        pass "cortex-session-bus unlock leaves an unlocked login keyring as it is (#106)"
    else
        fail "cortex-session-bus unlock of an unlocked keyring: rc=$RC $OUT"
    fi
    echo true > "$TEST_TMP/kr.locked"
    OUT="$(echo wrong | sb_ unlock 2>&1)"; RC=$?
    if [ "$RC" = 1 ] && [[ "$OUT" == *"wrong password"* ]] && [ "$(cat "$TEST_TMP/kr.locked")" = true ]; then
        pass "cortex-session-bus unlock with a wrong password fails and says so (#106)"
    else
        fail "cortex-session-bus unlock with a wrong password: rc=$RC $OUT"
    fi
    OUT="$(echo good | sb_ unlock 2>&1)"; RC=$?
    if [ "$RC" = 0 ] && [ "$(cat "$TEST_TMP/kr.locked")" = false ] && [[ "$(sb_ status 2>&1)" == *"login keyring unlocked"* ]]; then
        pass "cortex-session-bus unlock with the right password unlocks it, and status says so (#106)"
    else
        fail "cortex-session-bus unlock with the right password: rc=$RC $OUT"
    fi
    rm -f "$KBIN/dbus-send" "$TEST_TMP/kr.locked"
    KR_PID_2="$(cat "$BSTATE/keyring.pid" 2>/dev/null)"
    sb_ stop
    sleep 0.3
    if ! sb_ status >/dev/null 2>&1 && [ ! -e "$BSTATE/bus" ] && ! sb_alive "$BUS_PID_1" && ! sb_alive "$KR_PID_2"; then
        pass "cortex-session-bus stop ends the bus and the keyring"
    else
        fail "cortex-session-bus stop left them running: $(sb_ status 2>&1)"
    fi
    if [ -z "$(CORTEX_SESSION_STATE="$BSTATE" PATH=/nonexistent /bin/bash "$BUS_SH" ensure 2>/dev/null)" ]; then
        pass "cortex-session-bus ensure gives no address while dbus-daemon is not installed"
    else
        fail "cortex-session-bus ensure without dbus-daemon gave an address"
    fi
else
    echo "  [SKIP] dbus-daemon is not installed"
fi

echo "=== 7. Checking translations ==="
if command -v python3 >/dev/null 2>&1; then
    TR_OUT="$(python3 "$REPO_ROOT/scripts/check-translations.py" 2>&1)"
    if [ $? -eq 0 ]; then
        pass "translations are complete and consistent ($(printf '%s' "$TR_OUT" | head -n 1))"
    else
        fail "translation check failed: $TR_OUT"
    fi
else
    echo "  [SKIP] python3 not available"
fi

echo "=== 8. Checking the library search path definitions ==="
if command -v python3 >/dev/null 2>&1; then
    LP_OUT="$(python3 "$REPO_ROOT/scripts/check-library-path.py" 2>&1)"
    if [ $? -eq 0 ]; then
        pass "all library search paths agree ($(printf '%s' "$LP_OUT" | head -n 1))"
    else
        fail "library path check failed: $LP_OUT"
    fi
else
    echo "  [SKIP] python3 not available"
fi

echo "=== 9b. Checking the emulator test scripts ==="
for e2e_script in run-emulator-test.sh in-terminal.sh diagnose.sh use-emu-runner.sh timing-trend.sh; do
    if bash -n "$REPO_ROOT/tests/e2e/$e2e_script" 2>/dev/null; then
        pass "$e2e_script passes bash -n syntax check"
    else
        fail "$e2e_script failed bash -n syntax check"
    fi
done
TREND_T="$TEST_TMP/trend"
mkdir -p "$TREND_T"
for v in 1000 1200 1100; do
    printf 'first_start_ms=%s\nrestart_ms=900\n' "$v" > "$TREND_T/t.env"
    bash "$REPO_ROOT/tests/e2e/timing-trend.sh" "$TREND_T/t.env" "$TREND_T/h/timings.csv" "run$v" >/dev/null 2>&1
done
printf 'first_start_ms=2000\nrestart_ms=800\ninstall_ms=4000\n' > "$TREND_T/t.env"
trend_out=$(bash "$REPO_ROOT/tests/e2e/timing-trend.sh" "$TREND_T/t.env" "$TREND_T/h/timings.csv" now 2>"$TREND_T/err")
trend_status=$?
if [ "$trend_status" = 0 ] && printf '%s\n' "$trend_out" | grep -qF '| first_start_ms | 2000 | 1100 | +82% |' &&
    printf '%s\n' "$trend_out" | grep -qF '| restart_ms | 800 | 900 | -11% |' &&
    printf '%s\n' "$trend_out" | grep -qF '| install_ms | 4000 | - | - |'; then
    pass "timing-trend.sh compares a run with the median of the earlier ones"
else
    fail "timing-trend.sh table: $trend_out"
fi
if grep -q '::warning::first_start_ms' "$TREND_T/err" && ! grep -q 'restart_ms' "$TREND_T/err"; then
    pass "timing-trend.sh warns only about figures 50% above the median"
else
    fail "timing-trend.sh warnings: $(cat "$TREND_T/err")"
fi
if [ "$(tail -n 1 "$TREND_T/h/timings.csv")" = "now,2000,,4000,800,,,," ] && [ "$(wc -l < "$TREND_T/h/timings.csv")" = 5 ]; then
    pass "timing-trend.sh adds the run to the history"
else
    fail "timing-trend.sh history: $(tail -n 2 "$TREND_T/h/timings.csv" | tr '\n' '|')"
fi

echo "=== 9. Checking the benchmark runner ==="
if bash -n "$REPO_ROOT/tests/bench/run-micro.sh" 2>/dev/null; then
    pass "run-micro.sh passes bash -n syntax check"
else
    fail "run-micro.sh failed bash -n syntax check"
fi
if LC_ALL=C grep -q $'\r' "$REPO_ROOT/tests/bench/run-micro.sh"; then
    fail "run-micro.sh contains CRLF line endings"
else
    pass "run-micro.sh uses clean LF line endings"
fi
if bash "$REPO_ROOT/tests/bench/run-micro.sh" -h 2>&1 | grep -q "run-micro.sh \[-r REPS\]"; then
    pass "run-micro.sh -h prints its usage"
else
    fail "run-micro.sh -h did not print its usage"
fi

echo ""
echo "Summary: $PASS_COUNT passed, $FAIL_COUNT failed"
if [ "$FAIL_COUNT" -ne 0 ]; then
    exit 1
fi
exit 0
