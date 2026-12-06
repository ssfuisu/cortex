#!/bin/bash
# Runs inside a Cortex terminal session during the emulator test: run-emulator-test.sh types the
# command that starts it, as a user would. Every check is recorded in $OUT/results.txt as
# "PASS name" or "FAIL name: last lines of its output"; $OUT/done marks the end. $OUT is in shared
# storage, where adb can read it.
OUT="${CORTEX_E2E_OUT:-/sdcard/Download/cortex-e2e}"
mkdir -p "$OUT"
mkdir "$OUT/started" 2>/dev/null || exit 0 # the command was typed twice: run once
RESULTS="$OUT/results.txt"
: > "$RESULTS"
export DEBIAN_FRONTEND=noninteractive

# On the x86_64 test emulator Ubuntu runs through Android's ARM translator, which does not run every
# instruction that the CPU features it reports promise (apt's https method died of SIGILL): the
# crypto libraries are told to use their plain code there. Phones do not need this.
if [ -n "${CORTEX_E2E_EMULATOR:-}" ]; then
    export OPENSSL_armcap=0 GNUTLS_CPUID_OVERRIDE=0x1 NETTLE_FAT_OVERRIDE=none
    mkdir -p /etc/gcrypt
    printf '%s\n' arm-neon arm-aes arm-sha1 arm-sha2 arm-pmull arm-sha3 arm-sm3 arm-sm4 arm-sha512 \
        arm-sve arm-sve2 arm-sveaes arm-svepmull arm-svesha3 arm-svesm4 > /etc/gcrypt/hwf.deny
fi

# What the app's set-up left in the system (the profile scripts, apt and dpkg settings, users and
# groups, the wrappers in /usr/local/bin): a small archive for the local test lab, which has none of
# the app's own start-up steps. Nothing that holds a secret goes in it (no shadow files, none of
# ~/.cortex but the keys bar), as the run's output is kept as an artifact.
(cd / && tar -cf "$OUT/app-config.tar" --ignore-failed-read --exclude=etc/ssl --exclude=etc/ld.so.cache \
    etc/profile etc/profile.d etc/bash.bashrc etc/apt etc/dpkg etc/passwd etc/group \
    etc/hosts etc/hostname etc/sudoers etc/sudoers.d etc/resolv.conf etc/nsswitch.conf etc/environment etc/cortex etc/skel usr/local usr/sbin/policy-rc.d \
    usr/sbin/ldconfig usr/sbin/start-stop-daemon usr/sbin/mandb usr/lib/locale/C.UTF-8 usr/lib/locale/en_US.UTF-8 \
    var/lib/dpkg/status var/lib/cortex 2>/dev/null; cd "$HOME" && tar -rf "$OUT/app-config.tar" -C / --ignore-failed-read \
    "$(printf '%s' "$HOME" | sed 's#^/##')/.bashrc" "$(printf '%s' "$HOME" | sed 's#^/##')/.profile" "$(printf '%s' "$HOME" | sed 's#^/##')/.bash_profile" \
    "$(printf '%s' "$HOME" | sed 's#^/##')/.cortex/keys" "$(printf '%s' "$HOME" | sed 's#^/##')/.cortex/keys.example" 2>/dev/null) || true

passed=0
failed=0

# check NAME COMMAND...: runs COMMAND and records whether it succeeded, with its output.
check() {
    local name="$1" out
    shift
    if out=$("$@" 2>&1); then
        echo "PASS $name" >> "$RESULTS"
        passed=$((passed + 1))
        printf '\033[32m✓\033[0m %s\n' "$name"
    else
        echo "FAIL $name: $(printf '%s' "$out" | tail -n 5 | tr '\n' ' ')" >> "$RESULTS"
        failed=$((failed + 1))
        printf '\033[31m✗\033[0m %s\n' "$name"
    fi
    printf '%s\n' "$out" > "$OUT/log-$name.txt"
}

# expect NAME EXPECTED COMMAND...: like check, and the output must contain EXPECTED.
expect() {
    local name="$1" expected="$2"
    shift 2
    check "$name" bash -c 'out=$("$@" 2>&1); s=$?; printf "%s\n" "$out"; [ "$s" = 0 ] && [[ "$out" == *"$0"* ]]' "$expected" "$@"
}

{
    uname -a
    cat /etc/os-release
    id
    dpkg --print-architecture
    echo "page size: $(getconf PAGESIZE)"
    # What a program sees of itself: on an x86 device or emulator the ARM translator's own memory
    # file is among its descriptors (the hook keeps it open, privileged.c)
    echo "/proc/self/exe: $(readlink /proc/self/exe)"
    ls -l /proc/self/fd/ 2>&1 | sed -n '2,12p'
    df -h / 2>/dev/null
    LD_SHOW_AUXV=1 /bin/true | grep -E "AT_HWCAP|AT_PLATFORM"
    grep -m 1 -i features /proc/cpuinfo
} > "$OUT/system.txt" 2>&1

echo "Cortex end-to-end test"

# The system
check os-release grep -q 'VERSION_ID="26.04"' /etc/os-release
expect dpkg-arch "${CORTEX_E2E_ARCH:-arm64}" dpkg --print-architecture
expect id-cortex "uid=1000(cortex)" id
expect hostname-localhost "localhost" hostname
expect sudo-root "uid=0(root)" sudo -n id
expect proc-version "Linux" cat /proc/version
expect bash-arrays ok bash -c 'declare -A m=([a]=ok); echo "${m[a]}"'
# The system users and groups every Ubuntu has (packages' scripts use them), and sudo as a guide types it
expect base-users "man:x:6:12:" getent passwd man
expect base-groups "adm:x:4:" getent group adm
expect sudo ok sudo printf ok
expect pipes 100000 bash -c 'seq 1 100000 | sort -rn | head -n 1'
expect perl ok perl -e 'print "ok\n"'

# Files
# (set -x: the log shows the step that failed)
check files bash -xc '
    d=$(mktemp -d) && cd "$d" &&
    echo one > a && mv a b && ln -s b s && [ "$(readlink s)" = b ] && [ "$(cat s)" = one ] &&
    mkfifo p && [ -p p ] && rm -rf "$d"'
# Hard links are copies that show the link count and inode of a real link: link() and stat() in one
# perl, then ln and stat, separate processes that share the table of emulated links.
hard_links() {
    local d
    d=$(mktemp -d) && cd "$d" && echo one > a &&
        perl -e 'link("a", "b") or die "link: $!\n"; my @a = stat("a"); my @b = stat("b");
                 print "links=$a[3] ", ($a[1] == $b[1] ? "same" : "different"), " inode\n"' &&
        [ "$(cat b)" = one ] && cd / && rm -rf "$d"
}
export -f hard_links
expect hard-links "links=2 same inode" hard_links
# (what stat and perl see is printed, so that a failure shows which part differs)
hard_links_between_processes() {
    local d linked removed same=different
    d=$(mktemp -d) && cd "$d" && echo one > a && ln a b || return 1
    stat -c '%n: links %h, inode %i, device %d, modified %y' a b
    perl -e 'for (@ARGV) { my @s = stat($_); print "$_ (perl): links $s[3], inode $s[1], device $s[0], modified $s[9]\n" }' a b
    ls -l /var/lib/cortex/hardlinks
    linked=$(stat -c %h a)
    [ "$(stat -c %i a)" = "$(stat -c %i b)" ] && same=same
    rm b && removed=$(stat -c %h a)
    cd / && rm -rf "$d"
    echo "links $linked then $removed, $same inode"
}
export -f hard_links_between_processes
expect hard-links-shared "links 2 then 1, same inode" hard_links_between_processes
# The files Cortex makes belong to the active user (cortex 1000:1000 by default)
check own-files bash -c 'f=$(mktemp) && [ -O "$f" ] && [ -G "$f" ] && [ "$(stat -c %u:%g "$f")" = 1000:1000 ]; s=$?; rm -f "$f"; exit $s'
# Other users (ids.c): sudo elevates to root; runuser becomes the user, its files are its own;
# cortex-api no-fakeroot runs as the app's ordinary user; chown gives a file an owner
expect users-runuser "nobody 65534:65534 root" bash -c 'u=$(sudo runuser -u nobody -- bash -c "f=\$(mktemp); echo \$(id -un) \$(stat -c %u:%g \$f); rm -f \$f") && r=$(su -c "id -un") && echo "$u $r"'
expect users-no-fakeroot "cortex yes root" bash -c 'cortex-api no-fakeroot bash -c "echo \$(id -un) \$([ \$(id -u) -ne 0 ] && echo yes) \$(sudo id -un)"'
check users-chown bash -c 'f=$(mktemp) && sudo chown nobody:nogroup "$f" && [ "$(stat -c %U:%G "$f")" = nobody:nogroup ]; s=$?; rm -f "$f"; exit $s'
check sha256sum bash -c 'echo hi | sha256sum | grep -q ^98ea6e4f216f2fb4b69fff9b3a44842c38686ca685f3f55dc48c5d3fb1107be4'
# glibc's character set converters (gconv modules, loaded by glibc itself: GCONV_PATH), also in a
# program started with an empty environment
check iconv bash -c '[ "$(printf "caf\xe9" | iconv -f ISO-8859-1 -t UTF-8)" = "café" ] && [ "$(printf "\xfd\xf0" | env -i /usr/bin/iconv -f CP1254 -t UTF-8)" = "ığ" ]'
# bubblewrap answers that there are no namespaces in words GTK's image loader (glycin) knows: else it
# took the sandbox for available, no icon loaded and XFCE's session ended (a black desktop)
check bwrap-no-namespaces bash -c '! bwrap --unshare-all --die-with-parent /usr/bin/true 2>/tmp/bwrap.err && grep -q "No permissions to create a new namespace" /tmp/bwrap.err'
# Files of /proc that Android keeps from apps, made by the hook where the kernel refuses them
check proc-files bash -c 'read -r up _ < /proc/uptime && [ "${up%%.*}" -gt 0 ] && grep -q "^btime [0-9]" /proc/stat && [ "$(grep -c "^cpu[0-9]" /proc/stat)" -ge 1 ] && read -r l1 _ < /proc/loadavg && [ -n "$l1" ] && [ "$(cat /proc/sys/kernel/overflowuid)" = 65534 ] && { ! command -v uptime >/dev/null || uptime | grep -q "load average"; }'
# The network interfaces and addresses (glibc's getifaddrs() asks in ways Android refuses apps)
check network-interfaces bash -c 'hostname -I | grep -qE "[0-9a-f]" && { ! command -v python3 >/dev/null || python3 -c "import socket; assert socket.if_nameindex()"; }'
# Cortex's /etc/hosts, /etc/services and /etc/protocols (glibc reads Android's /etc from inside itself;
# the last two come with netbase, which the bootstrap does not have, as Ubuntu's base image does not)
check etc-hosts-services bash -c 'echo "10.11.12.13 cortex-e2e.test" | sudo tee -a /etc/hosts >/dev/null || { echo "cannot write /etc/hosts"; exit 1; }; getent ahosts cortex-e2e.test | grep -q 10.11.12.13 || { echo "getent ahosts: $(getent ahosts cortex-e2e.test)"; r=1; }; getent hosts cortex-e2e.test | grep -q 10.11.12.13 || { echo "getent hosts: $(getent hosts cortex-e2e.test)"; r=1; }; sudo sed -i "/cortex-e2e.test/d" /etc/hosts; [ -z "$r" ] || exit 1; if [ -f /etc/services ]; then getent services https | grep -q 443/tcp || { echo "getent services https: $(getent services https)"; exit 1; }; fi; if [ -f /etc/protocols ]; then getent protocols tcp | grep -qw 6 || { echo "getent protocols tcp: $(getent protocols tcp)"; exit 1; }; fi; if [ -f /etc/services ] && command -v python3 >/dev/null; then python3 -c "import socket; assert socket.getservbyname(\"ssh\") == 22; assert socket.getaddrinfo(\"127.0.0.1\", \"ssh\")[0][4][1] == 22"; fi'
check shared-storage bash -c 'echo hi > "$0/written-by-ubuntu.txt" && [ "$(cat "$0/written-by-ubuntu.txt")" = hi ]' "$OUT"
# 1.29.4: a rootfs path too long for PATH_MAX is refused, never cut short to another file's name
check long-path bash -c 'd=$(mktemp -d /tmp/cortex-longpath.XXXXXX) && p=$d; while [ $(( ${#CORTEX_ROOT} + ${#p} + 50 )) -lt 3900 ]; do p=$p/$(printf "%049d" 0); done; mkdir -p "$p" || exit 1; keep=$((4095 - ${#CORTEX_ROOT} - ${#p} - 1)); v=$(printf "%0${keep}d" 7); echo keep > "$p/$v" || exit 1; rm -f "$p/${v}EXTRA" 2>/dev/null; r=$(cat "$p/$v"); rm -rf "$d"; [ "$r" = keep ] || { echo "the file next to the long name: [$r]"; exit 1; }'
# POSIX shared memory and named semaphores (Python's multiprocessing locks and pools)
check posix-shm bash -c '! command -v python3 >/dev/null || python3 -c "
import multiprocessing as m, multiprocessing.shared_memory as sm
l = m.Lock(); l.acquire(); l.release()
assert m.Pool(2).map(abs, [-1, -2]) == [1, 2]
s = sm.SharedMemory(create=True, size=8); s.buf[0] = 7; t = sm.SharedMemory(name=s.name); assert t.buf[0] == 7; t.close(); s.close(); s.unlink()"'
# Service names without /etc/services (no netbase): the common ones known, an unknown one an error
check service-names bash -c '! command -v python3 >/dev/null || python3 -c "
import socket
assert socket.getaddrinfo(\"127.0.0.1\", \"ssh\", type=socket.SOCK_STREAM)[0][4][1] == 22
try:
    socket.getaddrinfo(\"127.0.0.1\", \"no-such-service-e2e\", type=socket.SOCK_STREAM); raise SystemExit(\"an unknown service gave a port\")
except socket.gaierror: pass
assert socket.getnameinfo((\"127.0.0.1\", 22), 0)[1] == \"ssh\", socket.getnameinfo((\"127.0.0.1\", 22), 0)"'
# A user's processes are theirs in /proc (ps, pgrep -u, top)
check proc-owner bash -c 'u=$(id -un); [ "$(stat -c %U /proc/$$)" = "$u" ] || { echo "stat /proc/$$: $(stat -c %U /proc/$$)"; exit 1; }; grep -q "^Uid:[[:space:]]*$(id -u)[[:space:]]" /proc/$$/status || { grep ^Uid: /proc/$$/status; exit 1; }; ! command -v pgrep >/dev/null || pgrep -u "$u" >/dev/null || { echo "pgrep -u $u finds nothing"; exit 1; }'
# Made /proc files read again after a rewind (vmstat 1, top)
check proc-reread bash -c '! command -v python3 >/dev/null || python3 -c "
import os, time
fd = os.open(\"/proc/uptime\", os.O_RDONLY); a = os.read(fd, 100); time.sleep(1.2); os.lseek(fd, 0, 0); b = os.read(fd, 100)
assert a != b, (a, b)"'
# locale-gen makes locales glibc finds (localedef --no-archive), and man pages are kept
if [ -x /usr/sbin/locale-gen ] && [ -d /usr/share/i18n/locales ] && [ -f /usr/share/i18n/locales/tr_TR ]; then
    check locale-gen bash -c 'sudo timeout 600 locale-gen tr_TR.UTF-8 >/tmp/locale-gen.log 2>&1 || { echo "locale-gen failed: $(tail -3 /tmp/locale-gen.log)"; exit 1; }; [ "$(LC_ALL=tr_TR.UTF-8 locale charmap 2>&1)" = UTF-8 ] || { echo "charmap: $(LC_ALL=tr_TR.UTF-8 locale charmap 2>&1); $(ls /usr/lib/locale)"; exit 1; }'
fi
check man-pages-kept grep -q '^path-include=/usr/share/man/' /etc/dpkg/dpkg.cfg.d/zz-cortex-man

# skip NAME WHY: a check left out
skip() {
    echo "SKIP $1: $2" >> "$RESULTS"
    printf '\033[33m-\033[0m %s\n' "$1"
}
# Without packages (E2E_NO_APT, the 16 KB image: its translator spins forever in apt's signature
# check of the package lists)
NO_APT="${CORTEX_E2E_NO_APT:-}"

# A Go program built without cgo (all of Ubuntu's Go programs, and the single files downloaded from a
# project's releases) makes its own system calls, so the hook is never loaded into it: Cortex adds
# code to its file that maps Ubuntu's paths and starts programs through the hook (hook/go_programs.c).
# tests/go/gotest in its "ubuntu" mode asks for what Go programs ask first.
GO_PROGRAM=/sdcard/Download/cortex-e2e-gotest
if [ -f "$GO_PROGRAM" ] && [ "$(dpkg --print-architecture)" = arm64 ]; then
    cp "$GO_PROGRAM" ~/gotest && chmod 755 ~/gotest
    # The control: the program as it was built (CORTEX_NO_GOSYS=1 adds nothing to it), which tells
    # whether this device (an emulator's translator) runs Go programs at all
    go_control=$(CORTEX_NO_GOSYS=1 timeout 180 ~/gotest ubuntu 2>&1)
    control_status=$?
    printf '%s\n' "$go_control" > "$OUT/log-go-control.txt"
    go_out=$(timeout 180 ~/gotest ubuntu 2>&1)
    go_status=$?
    printf '%s\n' "$go_out" > "$OUT/log-go-program.txt"
    if ! printf '%s' "$go_control" | grep -q '^os-release='; then
        # The program does not run even as built: that says nothing about the patch
        skip go-program "the program does not run here as it was built (status $control_status; with the patch: $go_status)"
    else
        check go-runs-as-built grep -q '^os-release=' "$OUT/log-go-control.txt"
        expect go-os-release 'os-release=PRETTY_NAME="Ubuntu' echo "$go_out"
        expect go-passwd "passwd-root=true" echo "$go_out"
        expect go-resolv-conf "resolv-conf=true" echo "$go_out"
        expect go-bash "stat-bash=true" echo "$go_out"
        expect go-zoneinfo "stat-zoneinfo=true" echo "$go_out"
        expect go-getwd "getwd=/etc" echo "$go_out"
        expect go-exec "exec-uname=aarch64 exit=0" echo "$go_out"
        expect go-exec-env "exec-env=hi exit=0" echo "$go_out"
        expect go-exec-status "exec-sh=/bin/sh exit=3" echo "$go_out"
        if getent hosts archive.ubuntu.com >/dev/null 2>&1; then
            expect go-dns "dns=true" echo "$go_out"
            expect go-https "https=200" echo "$go_out"
        else
            skip go-dns "no network here"
        fi
    fi
fi

# Packages from Ubuntu's archive. The app comes without package lists: the first install runs
# "apt-get update" by itself (/usr/local/bin/apt-get).
if [ -z "$NO_APT" ]; then
    expect apt-install "package lists are empty" sudo apt-get install -y --no-install-recommends hello python3-minimal
    check apt-update sudo apt-get update
    expect hello "Hello, world!" hello
    expect python3 "4" python3 -c 'print(2 + 2)'
    # A lock on a memfd, which Android's SELinux policy refuses an app (PHP's opcache keeps its lock so)
    expect memfd-lock "locked" python3 -c 'import fcntl, os
fd = os.memfd_create("lock")
fcntl.lockf(fd, fcntl.LOCK_EX)
fcntl.flock(fd, fcntl.LOCK_EX)
print("locked")'
else
    for name in apt-install apt-update hello python3 memfd-lock; do skip "$name" "no packages on this emulator"; done
fi

# cortex-api
expect api-info '"app"' cortex-api info
expect api-battery '"percentage"' cortex-api battery
check api-notification cortex-api notification -i e2e -t "Cortex e2e notification" -c "A notification from the terminal"
check notify-send notify-send "Cortex e2e notify-send" "A notification from notify-send"
expect api-clipboard e2e-clip bash -c 'echo e2e-clip | cortex-api clipboard-set && cortex-api clipboard-get'
# The names editors look for (Neovim's "+y and "+p)
expect editor-clipboard e2e-yank bash -c 'printf e2e-yank | termux-clipboard-set && termux-clipboard-get'
check api-toast cortex-api toast "Hello from Ubuntu"
expect api-wakelock on bash -c 'cortex-api wakelock on >/dev/null && cortex-api wakelock status; s=$?; cortex-api wakelock off >/dev/null; exit $s'
expect api-bad-command "unknown command" bash -c 'cortex-api no-such-command; [ $? = 1 ]'
expect api-mirror "https://" cortex-api mirror show
expect api-network " " cortex-api network

# Ubuntu's OpenSSH server (cortex-sshd installs it the first time), and a login with a key
ssh_login() {
    cortex-sshd start || return 1
    rm -f ~/.ssh/e2e ~/.ssh/e2e.pub
    ssh-keygen -q -t ed25519 -N '' -f ~/.ssh/e2e || return 1
    cortex-sshd key < ~/.ssh/e2e.pub || return 1
    local out s
    out="$(timeout 60 ssh -p 8022 -i ~/.ssh/e2e -o BatchMode=yes -o StrictHostKeyChecking=no \
        -o UserKnownHostsFile=/dev/null cortex@127.0.0.1 'echo ssh-login-ok as $(id -un) in $PWD' 2>&1)"
    s=$?
    echo "$out"
    cortex-sshd stop
    [ "$s" = 0 ] || { echo "--- sshd log"; tail -n 40 ~/.cortex/sshd.log; return 1; }
}
export -f ssh_login
if [ -z "$NO_APT" ]; then
    expect ssh-server "ssh-login-ok as cortex" ssh_login
else
    skip ssh-server "openssh-server is a package"
fi

# The desktop's X server (Ubuntu's Xvnc, as cortex-desktop starts it) on Android's kernel: it opens its
# Unix socket for the app (RFB), takes X programs on DISPLAY, and has shared memory (MIT-SHM, which
# the hook emulates). Only the server and xdpyinfo: the whole desktop is a large download.
x_server() {
    sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends tigervnc-standalone-server x11-utils \
        >/dev/null 2>&1 || { echo "apt-get install failed"; return 1; }
    sudo mkdir -p /etc/cortex && echo "DESKTOP=xfce" | sudo tee /etc/cortex/desktop.conf >/dev/null
    # no desktop session is installed here: a stand-in that runs as long as the X server
    local stub=/tmp/e2e-desktop-stub
    mkdir -p "$stub" && printf '#!/bin/bash\nexec -a dbus-launch sleep 600\n' > "$stub/dbus-launch" && chmod +x "$stub/dbus-launch"
    PATH="$stub:$PATH" cortex-desktop start --size 800x600 || { tail -n 30 ~/.cortex/desktop.log; return 1; }
    local display s=0
    display="$(cat /tmp/.cortex-desktop/display)"
    perl -MIO::Socket::UNIX -e '
        my $s = IO::Socket::UNIX->new(Peer => $ARGV[0]) or die "connect: $!\n";
        read($s, my $banner, 12) == 12 or die "no banner\n";
        print "rfb banner: $banner";' /tmp/.cortex-desktop/vnc.sock || s=1
    DISPLAY=":$display" xdpyinfo > /tmp/xdpyinfo.txt 2>&1 || s=1
    grep -E "dimensions|MIT-SHM" /tmp/xdpyinfo.txt
    grep -q "800x600 pixels" /tmp/xdpyinfo.txt && grep -q MIT-SHM /tmp/xdpyinfo.txt || s=1
    # a login shell of the terminal finds the running desktop on its own
    bash -lc 'echo "terminal DISPLAY=$DISPLAY"' | grep "DISPLAY=:$display" || s=1
    cortex-desktop stop
    sudo rm -rf /etc/cortex/desktop.conf "$stub"
    [ "$s" = 0 ] || { echo "--- desktop log"; tail -n 30 ~/.cortex/desktop.log; cat /tmp/xdpyinfo.txt | head -20; }
    return $s
}
export -f x_server
if [ -e /etc/cortex/desktop.conf ]; then
    skip x-server "a desktop of the user's is installed here"
elif [ -z "$NO_APT" ]; then
    expect x-server "rfb banner: RFB 003.008" x_server
else
    skip x-server "Xvnc is a package"
fi

# Ubuntu 26.04 dbus + systemd-sysusers: installing dbus must create messagebus via systemd-sysusers,
# dbus-launch must authenticate over Unix sockets as cortex, and removing dbus must succeed cleanly.
dbus_sysusers() {
    sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends dbus dbus-x11 \
        >/dev/null 2>&1 || { echo "apt-get install dbus failed"; return 1; }
    getent group messagebus >/dev/null || { echo "messagebus group missing"; return 1; }
    getent passwd messagebus >/dev/null || { echo "messagebus user missing"; return 1; }
    dbus-launch --exit-with-session bash -c 'test -n "$DBUS_SESSION_BUS_ADDRESS" && echo "dbus-session-ok"' || { echo "dbus-launch failed"; return 1; }
    sudo env DEBIAN_FRONTEND=noninteractive apt-get remove --auto-remove -y --no-install-recommends dbus dbus-x11 \
        >/dev/null 2>&1 || { echo "apt-get remove dbus failed"; return 1; }
    echo "dbus-remove-ok"
}
export -f dbus_sysusers
if [ -z "$NO_APT" ]; then
    expect dbus-sysusers "dbus-remove-ok" dbus_sysusers
else
    skip dbus-sysusers "dbus is a package"
fi

# A web server for the notification about it, which run-emulator-test.sh looks for (perl-base is
# part of every Ubuntu system); it answers for three minutes
perl -MIO::Socket::INET -e '
    my $s = IO::Socket::INET->new(LocalAddr => "127.0.0.1", LocalPort => 8642, Listen => 5, ReuseAddr => 1) or die "$!";
    $SIG{ALRM} = sub { exit 0 };
    alarm 180;
    while (my $c = $s->accept) { <$c>; print $c "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n\r\ncortex e2e\n"; close $c }
' > "$OUT/web-server.txt" 2>&1 &

echo "passed=$passed failed=$failed" > "$OUT/done"
echo
echo "$passed passed, $failed failed"
