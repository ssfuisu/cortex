#!/bin/bash
# cortex-desktop: a graphical Linux desktop (XFCE + Firefox) in Cortex, shown in the app's Desktop screen.
#
#   cortex-desktop install [--minimal|--full] [--no-firefox]
#                                             installs the XFCE desktop, its everyday apps and Firefox
#                                             (GNOME Web on 32-bit ARM, which has no Firefox)
#   cortex-desktop start [--size WxH]         starts it (the app opens its screen)
#   cortex-desktop stop | restart | status
#   cortex-desktop remove                     removes what install added
#
# The X server is Ubuntu's Xvnc. It listens on no network port: only on a Unix socket that the app
# alone can open (/tmp/.cortex-desktop/vnc.sock), and X programs reach it as DISPLAY=:1 through
# /tmp/.X11-unix. Sound goes from PulseAudio through a pipe to Android's speaker. There is no GPU:
# everything is drawn by the CPU, which is fine for editors, file managers, office programs and
# browsers, and slow for games and video.
set -u

R="${CORTEX_DESKTOP_ROOT:-}"
STATE="$R/tmp/.cortex-desktop"
SOCKET="$STATE/vnc.sock"
CONF="$R/etc/cortex/desktop.conf"
LOG_DIR="${HOME:-/root}/.cortex"
LOG="$LOG_DIR/desktop.log"
DEFAULT_SIZE="1280x720"

XFCE_PACKAGES="tigervnc-standalone-server tigervnc-tools dbus-x11 xauth x11-xserver-utils x11-utils
xfonts-base fonts-dejavu-core xfce4 xfce4-terminal thunar mousepad
adwaita-icon-theme librsvg2-common pulseaudio pulseaudio-utils xdg-utils curl ca-certificates"

# The everyday programs and panel plugins of a full XFCE desktop (an image viewer, a calculator, a
# PDF viewer, an archive manager and the programs it runs for .zip, .7z, .bz2 and .xz, thumbnails in
# the file manager, a spell checker, a media player, a task manager, screenshots, notifications, the
# Whisker menu...). Left out: what needs hardware or system services Android does not give (CD
# burning, battery, CPU frequency and load graphs, sensors, Wi-Fi, disk mounting, power management,
# polkit). --minimal skips them.
XFCE_APPS="ristretto xfce4-screenshooter xfce4-taskmanager xfce4-notifyd xfce4-whiskermenu-plugin
xfce4-clipman-plugin xfce4-notes-plugin xfce4-xkb-plugin xfce4-weather-plugin xfce4-systemload-plugin
xfce4-netload-plugin xfce4-places-plugin xfce4-genmon-plugin xfce4-timer-plugin
xfce4-smartbookmark-plugin xfce4-verve-plugin xfce4-pulseaudio-plugin xfce4-dict
thunar-archive-plugin thunar-media-tags-plugin xarchiver atril galculator parole pavucontrol
tango-icon-theme unzip zip 7zip bzip2 xz-utils tumbler aspell aspell-en"

die() {
    echo "cortex-desktop: $*" >&2
    exit 1
}

usage() {
    sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'
}

conf_value() {
    sed -n "s/^$1=//p" "$CONF" 2>/dev/null | tail -n 1
}

set_conf() {
    as_root mkdir -p "$(dirname "$CONF")"
    as_root touch "$CONF"
    if grep -q "^$1=" "$CONF" 2>/dev/null; then
        as_root sed -i "s|^$1=.*|$1=$2|" "$CONF"
    else
        echo "$1=$2" | as_root tee -a "$CONF" >/dev/null
    fi
}

as_root() {
    if [ -n "$R" ] || [ "$(id -u 2>/dev/null || echo 1000)" = 0 ]; then "$@"; else sudo "$@"; fi
}

# A process that runs (one that ended but was not reaped yet, a zombie, does not)
pid_alive() {
    [[ "${1:-}" =~ ^[0-9]+$ ]] && kill -0 "$1" 2>/dev/null && ! grep -q '^State:[[:space:]]*Z' "/proc/$1/status" 2>/dev/null
}

# Whether pid runs the program named (a pid of an ended process can be another's later)
pid_is() {
    pid_alive "$1" && tr '\0' ' ' 2>/dev/null </proc/"$1"/cmdline | grep -Eq "$2"
}

XVNC_NAMES='X(tig)?vnc'
SESSION_NAMES='dbus-launch|xfce4-session|startxfce4|setsid'

running_pid() {
    local pid
    pid="$(cat "$STATE/xvnc.pid" 2>/dev/null)" || return 1
    pid_is "$pid" "$XVNC_NAMES" && echo "$pid"
}

session_running() {
    pid_is "$(cat "$STATE/session.pid" 2>/dev/null)" "$SESSION_NAMES"
}

# One start or stop at a time (the app and a terminal can ask together)
take_lock() {
    mkdir -p "$STATE" 2>/dev/null && chmod 700 "$STATE"
    exec 9>"$STATE/lock" || return 0
    command -v flock >/dev/null 2>&1 && flock -w 60 9
}

# A display number that no X server holds: :1 unless a live one has it (its lock file names its pid)
free_display() {
    local n pid
    for ((n = ${1:-1}; n <= 9; n++)); do
        pid="$(tr -dc '0-9' 2>/dev/null <"$R/tmp/.X$n-lock")"
        if pid_alive "$pid"; then continue; fi
        rm -f "$R/tmp/.X$n-lock" "$R/tmp/.X11-unix/X$n"
        echo "$n"
        return 0
    done
    return 1
}

# The real program behind one that Cortex does not run when packages are installed (its stand-in
# does nothing, and the hook answers for a program of that name itself)
real_tool() {
    if [ -x "$R/usr/bin/$1.distrib" ]; then
        echo "$R/usr/bin/$1.distrib"
    elif [ -x "$R/usr/bin/$1" ] && mkdir -p "$STATE" && ln -sf "$R/usr/bin/$1" "$STATE/$1.real" 2>/dev/null; then
        echo "$STATE/$1.real"
    else
        return 1
    fi
}

# The databases of file types (/usr/share/mime) and of the programs that open them. Cortex leaves
# them out when packages are installed: they take time and a terminal has no use for them. But GTK
# cannot load a single icon without the first (XFCE's panel ended at once, its desktop stayed
# black), and a file manager does not know what opens a file without the second. They are built
# here: the first (a few seconds) when it is missing or a package added to or took from it (the
# directory of its sources changed: a file dpkg unpacks keeps the date it has in the package, so the
# files' own dates say nothing), the second (a moment) every time.
refresh_databases() {
    local dir real
    dir="$R/usr/share/mime"
    if [ -d "$dir/packages" ] && { [ ! -f "$dir/mime.cache" ] || [ -n "$(find "$dir/packages" -newer "$dir/mime.cache" -print -quit 2>/dev/null)" ]; }; then
        if real="$(real_tool update-mime-database)"; then
            as_root "$real" "$dir" >/dev/null 2>&1 || echo "cortex-desktop: update-mime-database failed" >&2
        fi
    fi
    dir="$R/usr/share/applications"
    if [ -d "$dir" ] && real="$(real_tool update-desktop-database)"; then
        as_root "$real" "$dir" >/dev/null 2>&1 || echo "cortex-desktop: update-desktop-database failed" >&2
    fi
}

installed_kind() {
    local kind
    kind="$(conf_value DESKTOP)"
    [ "$kind" = "xfce" ] && command -v Xvnc >/dev/null 2>&1 && echo "$kind"
}

pkg_installed() {
    dpkg-query -W -f='${Status}\n' "$1" 2>/dev/null | grep -q '^install ok installed'
}

# Runs apt-get install for the packages named
apt_install() {
    as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "$@"
}

# The packages of those named that are not installed
not_installed() {
    local p
    for p in "$@"; do pkg_installed "$p" || printf ' %s' "$p"; done
}

# Whether the firefox package installed is Ubuntu's (1:1snap1-...), which has no program in it
firefox_is_pointer() {
    dpkg-query -W -f='${Version}\n' firefox 2>/dev/null | grep -q snap
}

# The browser of the desktop. Mozilla builds Firefox for 64-bit ARM and PCs only, and Ubuntu's
# firefox package has no program in it: it is a pointer to the snap, and snaps cannot run on Android
# (it brought snapd, udev and systemd to 32-bit phones and no browser). There it is GNOME Web
# (Epiphany), which has WebKit, the engine of Safari.
browser_package() {
    case "$(dpkg --print-architecture 2>/dev/null)" in
        armhf|armel) echo epiphany-browser ;;
        *) echo firefox ;;
    esac
}

# Lists in desktop.packages those of the packages named that are installed now and were not before
# ($missing_before: one per line). Only what install really added is taken away by remove: a package
# that failed to install was listed too, and if the user installed it later, remove took it.
record_installed() {
    local p added=""
    for p in "$@"; do
        case $'\n'"$missing_before" in
            *$'\n'"$p"$'\n'*) pkg_installed "$p" && added="$added$p"$'\n' ;;
        esac
    done
    if [ -n "$added" ]; then
        printf '%s' "$added" | as_root tee -a "$R/etc/cortex/desktop.packages" >/dev/null
        as_root sort -u -o "$R/etc/cortex/desktop.packages" "$R/etc/cortex/desktop.packages" 2>/dev/null || true
    fi
}

# Android's ARM64 translator on x86_64 can spin when dash or Python launches
# a subprocess (#138). Limit the workaround to this command and its children.
translated_desktop() {
    [[ -z "$R" && -n "${CORTEX_ROOT:-}" && -x /system/bin/getprop &&
       $(/system/bin/getprop ro.product.cpu.abi) == x86_64 &&
       $(/system/bin/getprop ro.kernel.qemu) == 1 &&
       $(/system/bin/getprop ro.dalvik.vm.native.bridge) == libndk_translation.so &&
       $(dpkg --print-architecture) == arm64 ]]
}

desktop_package_env() {
    desktop_python_dir=$(mktemp -d "$CORTEX_ROOT/tmp/desktop-python.XXXXXXXX") || die "cannot prepare Python helpers"
    trap 'rm -f "$desktop_python_dir/sitecustomize.py"; rmdir "$desktop_python_dir"' EXIT
    cat >"$desktop_python_dir/sitecustomize.py" <<'PY' || die "cannot write Python helper"
# A pre-exec callback selects fork for the package helpers run by dpkg.
import subprocess
_original = subprocess.Popen.__init__

def _start(self, *args, **kwargs):
    if len(args) < 7 and kwargs.get("preexec_fn") is None:
        kwargs["preexec_fn"] = lambda: None
    _original(self, *args, **kwargs)

subprocess.Popen.__init__ = _start
PY
    export PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$desktop_python_dir${PYTHONPATH:+:$PYTHONPATH}"
}

# The stock glycin loader crashes in Berberis. Extract just the ARM64 library
# with an in-process PNG decoder. Keep both the APT lists and library private.
install_desktop_decoder() (
    set -eu
    local dest="$CORTEX_ROOT/usr/local/lib/cortex-xfce-compat"
    local lib=libgdk_pixbuf-2.0.so.0
    local work
    work=$(mktemp -d "$CORTEX_ROOT/tmp/desktop-gtk.XXXXXXXX") || exit 1
    trap 'rm -rf -- "$work"' EXIT
    cd "$work" || exit 1
    mkdir -p lists/partial unpack || exit 1
    echo "deb [signed-by=/usr/share/keyrings/ubuntu-archive-keyring.gpg] https://ports.ubuntu.com/ubuntu-ports noble-updates main" > ubuntu.list || exit 1
    local opts=(
        -o Dir::Etc::sourcelist="$work/ubuntu.list" -o Dir::Etc::sourceparts=-
        -o Dir::State::lists="$work/lists" -o Acquire::Languages=none
        -o Dir::Cache::pkgcache="" -o Dir::Cache::srcpkgcache=""
    )
    as_root apt-get "${opts[@]}" update || exit 1
    as_root apt-get "${opts[@]}" download libgdk-pixbuf-2.0-0/noble-updates || exit 1
    set -o pipefail
    dpkg-deb --fsys-tarfile ./*.deb | /system/bin/toybox tar -xf - -C "$work/unpack" || exit 1
    mkdir -p "$dest" || exit 1
    cp -L "unpack/usr/lib/aarch64-linux-gnu/$lib" "$work/decoder" || exit 1
    chmod 644 "$work/decoder" || exit 1
    mv -f "$work/decoder" "$dest/$lib"
)

cmd_install() {
    local kind="xfce" firefox=1 apps=1
    for arg in "$@"; do
        case "$arg" in
            xfce|xfce4|--firefox) ;;
            --full) apps=1 ;;
            --no-firefox) firefox=0 ;;
            --minimal) apps=0 ;;
            *) die "unknown option: $arg" ;;
        esac
    done
    if [[ $translated == 1 ]]; then desktop_package_env; fi
    local packages="$XFCE_PACKAGES" app_packages="" browser browser_name="Firefox" missing
    browser="$(browser_package)"
    [ "$browser" = epiphany-browser ] && browser_name="GNOME Web"
    [ "$apps" = 1 ] && app_packages="$XFCE_APPS"
    # What was there before stays when the desktop is removed: only the packages installed here are listed
    as_root mkdir -p "$(dirname "$CONF")"
    local p
    missing_before=""
    for p in $packages $app_packages $browser; do
        pkg_installed "$p" || missing_before="$missing_before$p"$'\n'
    done
    # The links Cortex made to its Android opener step aside for the real ones (update-alternatives)
    for p in x-www-browser xdg-open; do
        [ "$(readlink "/usr/bin/$p" 2>/dev/null)" = /usr/local/bin/xdg-open ] && as_root rm -f "/usr/bin/$p"
    done
    local what="the XFCE desktop"
    [ "$apps" = 1 ] && what="$what, its everyday apps" || what="$what (minimal)"
    [ "$firefox" = 1 ] && what="$what and $browser_name"
    echo "Installing $what. This downloads packages from Ubuntu's archive."
    as_root apt-get update || die "apt-get update failed"
    # shellcheck disable=SC2086
    if ! apt_install $packages; then
        # shellcheck disable=SC2086
        record_installed $packages
        # apt-get also fails when a package that has nothing to do with the desktop is broken (one that
        # an earlier installation left half configured): that is no reason to leave the desktop out
        # shellcheck disable=SC2086
        missing="$(not_installed $packages)"
        [ -z "$missing" ] || die "these packages could not be installed (see above):$missing"
        echo "cortex-desktop: apt-get reported an error (see above), but everything the desktop needs is installed: going on." >&2
    fi
    # shellcheck disable=SC2086
    record_installed $packages
    # The apps are extras: the desktop works without them. One that cannot be installed (not in the
    # archive, a download that failed) failed them all in a single apt-get: then they are installed
    # one by one, and the ones left out are named.
    if [ -n "$app_packages" ]; then
        # shellcheck disable=SC2086
        if ! apt_install $app_packages; then
            local failed=""
            for p in $app_packages; do
                pkg_installed "$p" && continue
                apt_install "$p" >/dev/null 2>&1 || pkg_installed "$p" || failed="$failed $p"
            done
            [ -n "$failed" ] && echo "cortex-desktop: these apps could not be installed:$failed" >&2
        fi
        # shellcheck disable=SC2086
        record_installed $app_packages
    fi
    if [ "$firefox" = 1 ]; then
        if [ "$browser" = firefox ]; then
            install_firefox || echo "cortex-desktop: Firefox was not installed (see above)." >&2
        else
            install_other_browser "$browser" || echo "cortex-desktop: $browser_name was not installed (see above)." >&2
        fi
        record_installed "$browser"
    fi
    refresh_databases
    if [[ $translated == 1 ]]; then
        install_desktop_decoder || die "cannot install the emulator image loader; retry cortex-desktop install"
    fi
    set_conf DESKTOP "$kind"
    echo "The desktop is installed. Open it from the app's menu (Desktop), or run: cortex-desktop start"
}

# 32-bit ARM: see browser_package. Cortex installed Ubuntu's firefox there before 1.30.13: once there
# is a browser that works, that pointer goes, and snapd with it if apt only brought it for the pointer.
# (What else came along, such as ssh, stays: it may be in use by now. "apt autoremove" takes it away.)
install_other_browser() {
    local gone="firefox"
    echo "Installing GNOME Web (Epiphany): there is no Firefox for 32-bit ARM."
    apt_install "$1" || pkg_installed "$1" || return 1
    if grep -qx firefox "$R/etc/cortex/desktop.packages" 2>/dev/null && firefox_is_pointer; then
        echo "Removing Ubuntu's firefox package, which only points to a snap (snaps do not run on Android)."
        [ "$(apt-mark showauto snapd 2>/dev/null)" = snapd ] && gone="$gone snapd"
        # shellcheck disable=SC2086
        if as_root env DEBIAN_FRONTEND=noninteractive apt-get remove -y --no-install-recommends $gone; then
            as_root sed -i '/^firefox$/d' "$R/etc/cortex/desktop.packages"
        fi
    fi
    return 0
}

# Ubuntu's firefox package is only a pointer to the snap, which needs snapd: Mozilla's own apt
# repository has the real program.
install_firefox() {
    echo "Installing Firefox from Mozilla's apt repository (packages.mozilla.org)."
    as_root mkdir -p /etc/apt/keyrings || return 1
    local tmpkey
    tmpkey="$(mktemp)" || return 1
    if ! curl -fsSL https://packages.mozilla.org/apt/repo-signing-key.gpg -o "$tmpkey" || [ ! -s "$tmpkey" ]; then
        rm -f "$tmpkey"
        return 1
    fi
    as_root install -m 0644 "$tmpkey" /etc/apt/keyrings/packages.mozilla.org.asc || { rm -f "$tmpkey"; return 1; }
    rm -f "$tmpkey"
    local list_file="/etc/apt/sources.list.d/mozilla.list"
    local pin_file="/etc/apt/preferences.d/mozilla"
    local list_bak="" pin_bak=""
    if [ -f "$list_file" ]; then
        list_bak="$(mktemp)" && cp -p "$list_file" "$list_bak" || list_bak=""
    fi
    if [ -f "$pin_file" ]; then
        pin_bak="$(mktemp)" && cp -p "$pin_file" "$pin_bak" || pin_bak=""
    fi
    restore_mozilla_apt() {
        if [ -n "$list_bak" ] && [ -f "$list_bak" ]; then
            as_root install -m 0644 "$list_bak" "$list_file" >/dev/null 2>&1 || true
        else
            as_root rm -f "$list_file"
        fi
        if [ -n "$pin_bak" ] && [ -f "$pin_bak" ]; then
            as_root install -m 0644 "$pin_bak" "$pin_file" >/dev/null 2>&1 || true
        else
            as_root rm -f "$pin_file"
        fi
        rm -f "$list_bak" "$pin_bak"
    }
    if ! echo "deb [signed-by=/etc/apt/keyrings/packages.mozilla.org.asc] https://packages.mozilla.org/apt mozilla main" |
        as_root tee "$list_file" >/dev/null; then
        restore_mozilla_apt
        return 1
    fi
    if ! printf 'Package: *\nPin: origin packages.mozilla.org\nPin-Priority: 1000\n' |
        as_root tee "$pin_file" >/dev/null; then
        restore_mozilla_apt
        return 1
    fi
    if ! { as_root apt-get update && { apt_install firefox || { pkg_installed firefox && ! firefox_is_pointer; }; }; }; then
        restore_mozilla_apt
        return 1
    fi
    # The repository is taken away with the desktop only if it was added here: one the user had
    # set up before stays (remove deleted it)
    if [ -z "$list_bak" ]; then
        echo "$list_file" | as_root tee -a "$R/etc/cortex/desktop.mozilla" >/dev/null
    fi
    if [ -z "$pin_bak" ]; then
        echo "$pin_file" | as_root tee -a "$R/etc/cortex/desktop.mozilla" >/dev/null
    fi
    rm -f "$list_bak" "$pin_bak"
    ensure_firefox_prefs
}

# Android stops an app's child processes past a limit (32 for all apps together on Android 12 and
# later, the "phantom process" limit; Android 14 has a developer option to lift it). Firefox starts
# one process per site and keeps more ready, about 20 with the desktop's own, so pages stayed blank
# or their tab crashed when Android killed one. One process for the pages, none kept in reserve.
# These are defaults: about:config changes them, and they stay through Firefox updates.
FIREFOX_PREFS='// Cortex: Android stops the processes of an app past a limit: few processes for Firefox.
pref("dom.ipc.processCount", 1);
pref("dom.ipc.processCount.webIsolated", 1);
pref("fission.autostart", false);
pref("dom.ipc.processPrelaunch.enabled", false);
pref("dom.ipc.processPrelaunch.fission.number", 0);
pref("dom.ipc.keepProcessesAlive.web", 0);
pref("browser.tabs.remote.separatePrivilegedContentProcess", false);
pref("browser.tabs.remote.separatePrivilegedMozillaWebContentProcess", false);
pref("browser.tabs.remote.separateFileUriProcess", false);
pref("network.process.enabled", false);'

# Writes them where an installed Firefox reads its defaults (Mozilla's package, or Ubuntu's ESR)
ensure_firefox_prefs() {
    local d f
    for d in /usr/lib/firefox /usr/lib/firefox-esr; do
        [ -d "$R$d/defaults/pref" ] || continue
        f="$R$d/defaults/pref/cortex.js"
        [ "$(cat "$f" 2>/dev/null)" = "$FIREFOX_PREFS" ] && continue
        # the session starts with no one to type a password: sudo -n, which never asks for one
        { printf '%s\n' "$FIREFOX_PREFS" >"$f"; } 2>/dev/null ||
            printf '%s\n' "$FIREFOX_PREFS" | sudo -n tee "$f" >/dev/null 2>&1 || true
    done
}

cmd_remove() {
    if [[ $translated == 1 ]]; then desktop_package_env; fi
    cmd_stop >/dev/null 2>&1
    # Recover cleanly if a previous removal left dbus/systemd packages half-configured (missing messagebus)
    if command -v systemd-sysusers >/dev/null 2>&1; then
        as_root systemd-sysusers >/dev/null 2>&1 || true
    fi
    as_root env DEBIAN_FRONTEND=noninteractive dpkg --configure -a >/dev/null 2>&1 || true
    # Only what the desktop installed (packages that were there before it stay)
    local packages="" p
    for p in $(cat "$R/etc/cortex/desktop.packages" 2>/dev/null); do
        dpkg-query -W -f='${Status}\n' "$p" 2>/dev/null | grep -q '^install ok installed' && packages="$packages $p"
    done
    if [ -n "$packages" ]; then
        # --auto-remove + --no-install-recommends stops apt from pulling in dbus-user-session/systemd
        # to satisfy a soon-to-be-autoremoved dependency (such as dconf-service) when removing dbus-x11.
        # shellcheck disable=SC2086
        as_root env DEBIAN_FRONTEND=noninteractive apt-get remove --auto-remove -y --no-install-recommends $packages ||
            die "the packages could not be removed (see above); the desktop stays installed"
        as_root env DEBIAN_FRONTEND=noninteractive apt-get autoremove -y --no-install-recommends || true
    fi
    local f
    for f in $(cat "$R/etc/cortex/desktop.mozilla" 2>/dev/null); do
        case "$f" in
            /etc/apt/sources.list.d/mozilla.list|/etc/apt/preferences.d/mozilla) as_root rm -f "$f" ;;
        esac
    done
    # Firefox's defaults from here, once Firefox is gone (dpkg leaves files it did not install)
    for f in /usr/lib/firefox /usr/lib/firefox-esr; do
        [ -e "$R$f/defaults/pref/cortex.js" ] && [ ! -e "$R$f/application.ini" ] && as_root rm -f "$R$f/defaults/pref/cortex.js"
    done
    as_root rm -f "$R/etc/cortex/desktop.packages" "$R/etc/cortex/desktop.mozilla"
    if [[ $translated == 1 ]]; then
        rm -f "$CORTEX_ROOT/usr/local/lib/cortex-xfce-compat/libgdk_pixbuf-2.0.so.0"
        rmdir "$CORTEX_ROOT/usr/local/lib/cortex-xfce-compat" 2>/dev/null || true
    fi
    set_conf DESKTOP ""
    echo "The desktop was removed."
}

session_command() {
    echo "startxfce4"
}

# Ends the desktop's PulseAudio. "pulseaudio --kill" does not find it here: it looks for a process
# named pulseaudio, and Cortex's programs run as ld.so with their name as an argument. So it was
# never stopped, and every start of the desktop left one more behind, the new one without its socket
# (the old one still held it). Ours are known by the pid kept at their start and by their socket.
stop_audio() {
    local pid i theirs="module-native-protocol-unix socket=$STATE/pulse.sock"
    pid="$(cat "$STATE/pulse.pid" 2>/dev/null)"
    pid_is "$pid" pulseaudio && kill "$pid" 2>/dev/null
    command -v pkill >/dev/null 2>&1 && pkill -f "$theirs" 2>/dev/null
    # all of them gone before the socket is taken away: one that ends later removes it as it goes,
    # which would be the next one's
    for i in $(seq 1 30); do
        if ! pid_is "$pid" pulseaudio && ! { command -v pgrep >/dev/null 2>&1 && pgrep -f "$theirs" >/dev/null 2>&1; }; then break; fi
        sleep 0.1
    done
    if pid_is "$pid" pulseaudio; then kill -9 "$pid" 2>/dev/null; fi
    command -v pkill >/dev/null 2>&1 && pkill -9 -f "$theirs" 2>/dev/null
    rm -f "$STATE/pulse.pid" "$STATE/pulse.server" "$STATE/pulse.sock"
}

# The sound server is shared with the terminal's programs (cortex-audio starts the same one, on the
# same socket). One that runs is used as it is, and only one the desktop started itself is ended
# with the desktop ($STATE/pulse.by-desktop): starting or stopping the desktop restarted it, and
# what played in a terminal went silent.
stop_desktop_audio() {
    if [ -e "$STATE/pulse.by-desktop" ]; then
        stop_audio
        rm -f "$STATE/pulse.by-desktop"
    fi
}

start_audio() {
    command -v pulseaudio >/dev/null 2>&1 || return 0
    local fifo="$STATE/audio.fifo" pid i
    pid="$(cat "$STATE/pulse.pid" 2>/dev/null)"
    if [ -S "$STATE/pulse.sock" ] && pid_is "$pid" pulseaudio; then
        echo "unix:$STATE/pulse.sock" >"$STATE/pulse.server"
        return 0
    fi
    [ -p "$fifo" ] || { rm -f "$fifo"; mkfifo -m 600 "$fifo" 2>/dev/null; } || return 0
    stop_audio
    : >"$STATE/pulse.by-desktop"
    # No shared memory between PulseAudio and its programs (they talk over the socket), no realtime
    # priority (Android does not give it), and one output: the pipe the app reads and plays. Not as
    # its own daemon and without its pid file (see stop_audio): in a session of its own, like the X server.
    setsid pulseaudio --daemonize=no --use-pid-file=no --exit-idle-time=-1 --disallow-exit --disable-shm=yes \
        --realtime=no --high-priority=no --log-target=file:"$LOG_DIR/pulseaudio.log" -n \
        -L "module-native-protocol-unix socket=$STATE/pulse.sock auth-anonymous=1" \
        -L "module-pipe-sink file=$fifo format=s16le rate=44100 channels=2 sink_name=android" \
        -L "module-always-sink" </dev/null >/dev/null 2>&1 9>&- &
    pid=$!
    echo "$pid" >"$STATE/pulse.pid"
    # its socket is there within a moment; a desktop without sound is still a desktop
    for i in $(seq 1 50); do
        [ -S "$STATE/pulse.sock" ] && break
        pid_alive "$pid" || break
        sleep 0.1
    done
    if [ -S "$STATE/pulse.sock" ]; then
        echo "unix:$STATE/pulse.sock" >"$STATE/pulse.server"
        if [ -d "$R/etc/alsa/conf.d" ] && [ -w "$R/etc/alsa/conf.d" ] && [ ! -e "$R/etc/alsa/conf.d/99-cortex-pulse.conf" ]; then
            for d in "$R/usr/lib/aarch64-linux-gnu/alsa-lib" "$R/usr/lib/arm-linux-gnueabihf/alsa-lib" "$R/usr/lib/alsa-lib"; do
                if [ -e "$d/libasound_module_pcm_pulse.so" ]; then
                    printf 'pcm.!default {\n    type pulse\n    fallback "sysdefault"\n}\nctl.!default {\n    type pulse\n    fallback "sysdefault"\n}\n' >"$R/etc/alsa/conf.d/99-cortex-pulse.conf" 2>/dev/null || true
                    break
                fi
            done
        fi
    else
        # not one that runs on without anyone knowing its socket
        stop_audio
    fi
}

start_xserver() {
    local display="$1" size="$2" pid
    rm -f "$SOCKET"
    : >"$LOG"
    # -rfbport -1: no TCP port, the Unix socket only (mode 0600: this app's user alone). setsid: a
    # session of its own, so that the end of the terminal that started it (the app runs this command
    # on a pseudo-terminal of its own) sends it no SIGHUP, which makes an X server reset.
    # -SendPrimary=0: only what is copied (the CLIPBOARD) goes to Android's clipboard. Text that is
    # only selected (the PRIMARY) replaced what had been copied on the phone, at every selection.
    setsid Xvnc ":$display" -geometry "$size" -depth 24 -rfbunixpath "$SOCKET" -rfbunixmode 0600 -rfbport -1 \
        -SecurityTypes None -nolisten tcp -AlwaysShared -AcceptSetDesktopSize -dpi 96 -SendPrimary=0 \
        </dev/null >>"$LOG" 2>&1 9>&- &
    pid=$!
    echo "$pid" >"$STATE/xvnc.pid"
    echo "$display" >"$STATE/display"
    local waited=0
    while [ ! -S "$SOCKET" ] || [ ! -S "$R/tmp/.X11-unix/X$display" ]; do
        if ! pid_alive "$pid"; then
            rm -f "$STATE/xvnc.pid"
            # Another app can hold the abstract X socket without sharing
            # the lock directory. Retry only this specific failure.
            if [[ $translated == 1 ]] && grep -q 'server already running' "$LOG"; then
                return 1
            fi
            tail -n 15 "$LOG" >&2
            die "the X server did not start (log: $LOG)"
        fi
        sleep 0.5
        waited=$((waited + 1))
        if [ "$waited" -ge 120 ]; then
            kill "$pid" 2>/dev/null
            rm -f "$STATE/xvnc.pid" "$SOCKET"
            die "the X server did not start within a minute (log: $LOG)"
        fi
    done
    return 0
}

cmd_start() {
    local size="" pid
    while [ $# -gt 0 ]; do
        case "$1" in
            --size) [ "$#" -ge 2 ] || die "--size needs a value, such as 1280x720"; size="$2"; shift 2 ;;
            --size=*) size="${1#--size=}"; shift ;;
            *) die "unknown option: $1" ;;
        esac
    done
    [[ -z "$size" || "$size" =~ ^[0-9]{3,4}x[0-9]{3,4}$ ]] || die "the size is WIDTHxHEIGHT, such as 1280x720"
    [ -n "$(installed_kind)" ] || die "the desktop is not installed: cortex-desktop install"
    take_lock
    if pid="$(running_pid)"; then
        if ! session_running; then
            # the X server outlived its desktop (logged out, or it crashed): a new one on it
            start_session "$(cat "$STATE/display" 2>/dev/null || echo 1)" || die "the desktop did not start (log: $LOG)"
        fi
        echo "The desktop is running (DISPLAY=:$(cat "$STATE/display" 2>/dev/null || echo 1))."
        return 0
    fi
    mkdir -p "$STATE" "$STATE/runtime" "$LOG_DIR"
    chmod 700 "$STATE" "$STATE/runtime"
    # Pre-create X11 and ICE socket directories owned by root with sticky bit 1777 so non-root
    # xfce4-session/Xvnc do not stall on "_IceTransmkdir: ERROR: euid != 0".
    as_root mkdir -p -m 1777 "$R/tmp/.X11-unix" "$R/tmp/.ICE-unix" 2>/dev/null || mkdir -p "$R/tmp/.X11-unix" "$R/tmp/.ICE-unix"
    as_root chmod 1777 "$R/tmp" "$R/tmp/.X11-unix" "$R/tmp/.ICE-unix" 2>/dev/null || true
    local display
    display="$(free_display)" || die "no free X display (:1 to :9 are taken)"
    [ -n "$size" ] || size="$(conf_value SIZE)"
    [ -n "$size" ] || size="$DEFAULT_SIZE"
    until start_xserver "$display" "$size"; do
        display="$(free_display "$((display + 1))")" || die "no free X display (:1 to :9 are taken)"
    done
    start_audio
    if ! start_session "$display"; then
        stop_processes
        stop_desktop_audio
        die "the desktop did not start (log: $LOG)"
    fi
    echo "The desktop is running: DISPLAY=:$display (programs started from the terminal open on it)."
}

# XFCE's window manager blends the windows together itself (shadows, transparency) unless told
# otherwise, and without a GPU the CPU does that for every change on the screen. Also point
# xfdesktop at an installed XFCE wallpaper instead of Ubuntu's missing xubuntu-wallpaper.png
# (which otherwise left the entire desktop background pitch black). Both files are only created
# when missing so user changes are preserved.
ensure_xfce_defaults() {
    local dir="${HOME}/.config/xfce4/xfconf/xfce-perchannel-xml"
    mkdir -p "$dir" || return 0
    if [ ! -e "$dir/xfwm4.xml" ]; then
        cat >"$dir/xfwm4.xml" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>

<channel name="xfwm4" version="1.0">
  <property name="general" type="empty">
    <property name="use_compositing" type="bool" value="false"/>
  </property>
</channel>
EOF
    fi
    if [ ! -e "$dir/xfce4-desktop.xml" ]; then
        local wp=""
        for cand in \
            /usr/share/backgrounds/xfce/xfce-blue.jpg \
            /usr/share/backgrounds/xfce/xfce-shapes.svg \
            /usr/share/backgrounds/xfce/xfce-teal.svg; do
            if [ -f "$R$cand" ]; then
                wp="$cand"
                break
            fi
        done
        local img_style=0
        [ -n "$wp" ] && img_style=5
        cat >"$dir/xfce4-desktop.xml" <<EOF
<?xml version="1.0" encoding="UTF-8"?>

<channel name="xfce4-desktop" version="1.0">
  <property name="backdrop" type="empty">
    <property name="screen0" type="empty">
      <property name="monitorVNC-0" type="empty">
        <property name="workspace0" type="empty">
          <property name="color-style" type="int" value="0"/>
          <property name="image-style" type="int" value="$img_style"/>
          <property name="last-image" type="string" value="$wp"/>
          <property name="rgba1" type="array">
            <value type="double" value="0.117647"/>
            <value type="double" value="0.160784"/>
            <value type="double" value="0.231373"/>
            <value type="double" value="1.000000"/>
          </property>
        </property>
      </property>
      <property name="monitor0" type="empty">
        <property name="workspace0" type="empty">
          <property name="color-style" type="int" value="0"/>
          <property name="image-style" type="int" value="$img_style"/>
          <property name="last-image" type="string" value="$wp"/>
          <property name="rgba1" type="array">
            <value type="double" value="0.117647"/>
            <value type="double" value="0.160784"/>
            <value type="double" value="0.231373"/>
            <value type="double" value="1.000000"/>
          </property>
        </property>
      </property>
    </property>
  </property>
</channel>
EOF
    fi
}

# The desktop's session on the X server of display $1; fails when it ends at once
start_session() {
    local display="$1" pulse=""
    refresh_databases
    ensure_xfce_defaults
    ensure_firefox_prefs
    mkdir -p "$STATE/runtime" 2>/dev/null && chmod 700 "$STATE/runtime" 2>/dev/null
    [ -f "$STATE/pulse.server" ] && pulse="$(cat "$STATE/pulse.server")"
    (
        cd "$HOME" || exit 1
        unset SESSION_MANAGER DBUS_SESSION_BUS_ADDRESS
        # NO_AT_BRIDGE: there is no accessibility bus here, and every GTK program waited for it and
        # wrote a warning
        export DISPLAY=":$display" XDG_SESSION_TYPE=x11 XDG_CURRENT_DESKTOP=XFCE XDG_RUNTIME_DIR="$STATE/runtime" NO_AT_BRIDGE=1
        # WebKit's programs (GNOME Web...) ended at once: their sandbox needs namespaces, which Android
        # gives no app. And GTK 4 and WebKit drew through OpenGL, which without a GPU is the CPU's work
        # done the long way: they draw with it directly.
        export WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS="${WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS:-1}" \
            WEBKIT_DISABLE_COMPOSITING_MODE="${WEBKIT_DISABLE_COMPOSITING_MODE:-1}" GSK_RENDERER="${GSK_RENDERER:-cairo}"
        [ -n "$pulse" ] && export PULSE_SERVER="$pulse"
        if [[ $translated == 1 ]]; then
            local decoder="$CORTEX_ROOT/usr/local/lib/cortex-xfce-compat"
            if [[ -r "$decoder/libgdk_pixbuf-2.0.so.0" ]]; then
                export LD_LIBRARY_PATH="$decoder${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
            fi
        fi
        # shellcheck disable=SC2046
        exec setsid dbus-launch --exit-with-session $(session_command)
    ) </dev/null >>"$LOG" 2>&1 9>&- &
    local session=$!
    echo "$session" >"$STATE/session.pid"
    sleep 1
    if ! pid_alive "$session"; then
        tail -n 15 "$LOG" >&2
        rm -f "$STATE/session.pid"
        return 1
    fi
}

# Ends the session and the X server (only processes that are still theirs), and waits for them
stop_processes() {
    local f pid names stopped=1 i
    for f in session.pid xvnc.pid; do
        names="$SESSION_NAMES"
        [ "$f" = xvnc.pid ] && names="$XVNC_NAMES"
        pid="$(cat "$STATE/$f" 2>/dev/null)"
        if pid_is "$pid" "$names"; then
            kill "$pid" 2>/dev/null && stopped=0
            # the old server removes its socket as it ends: not after a new one made it
            for i in $(seq 1 50); do pid_alive "$pid" || break; sleep 0.1; done
        fi
        rm -f "$STATE/$f"
    done
    return $stopped
}

cmd_stop() {
    take_lock
    local stopped=0
    stop_processes && stopped=1
    stop_desktop_audio
    rm -f "$SOCKET"
    if [ "$stopped" = 1 ]; then echo "The desktop was stopped."; else echo "The desktop was not running."; fi
}

cmd_status() {
    local kind
    kind="$(installed_kind)"
    if [ -z "$kind" ]; then
        echo "not installed"
        return 3
    fi
    if running_pid >/dev/null; then
        echo "running ($kind, DISPLAY=:$(cat "$STATE/display" 2>/dev/null || echo 1))"
        return 0
    fi
    echo "stopped ($kind)"
    return 1
}

translated=0
if translated_desktop; then
    translated=1
    export CORTEX_DESKTOP_BASH=1
fi

case "${1:-start}" in
    install) shift; cmd_install "$@" ;;
    remove|uninstall) cmd_remove ;;
    start) shift; cmd_start "$@" ;;
    stop) cmd_stop ;;
    restart) shift; cmd_stop >/dev/null; cmd_start "$@" ;;
    status) cmd_status ;;
    -h|--help|help) usage ;;
    *) usage >&2; exit 2 ;;
esac
