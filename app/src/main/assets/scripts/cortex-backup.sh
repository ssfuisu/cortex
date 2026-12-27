#!/bin/bash
# cortex-backup: back up and restore your Cortex home directory.
#
#   cortex-backup [create] [-o FILE] [--include-caches] [--include PATH]...
#   cortex-backup restore FILE [--yes] [--no-packages]
#   cortex-backup packages [--yes]
#   cortex-backup list [DIR]
#
# A backup is a .tar.gz with the paths "home/..." and "root/..." relative to the Cortex root, so it
# can be restored into a fresh install. The installed programs (/usr, /etc) are not part of it, but
# the list of the packages installed with apt is, with the apt sources of other vendors
# (home/.cortex/backup): restore installs the ones that are missing. Other paths are only in it when
# --include names them; home/.cortex/backup/include.list then lists them, and restore takes no others.
set -u

ROOT="${CORTEX_ROOT:-}"
if [ -z "$ROOT" ] || [ ! -d "$ROOT" ]; then
    echo "cortex-backup: CORTEX_ROOT is not set or not a directory (run this inside Cortex)." >&2
    exit 1
fi

DEFAULT_DIR="${CORTEX_BACKUP_DIR:-}"
if [ -z "$DEFAULT_DIR" ]; then
    if [ -d /sdcard/Download ] && [ -w /sdcard/Download ]; then
        DEFAULT_DIR=/sdcard/Download
    else
        DEFAULT_DIR="$ROOT/home/backups"
    fi
fi

usage() {
    cat <<EOF
Usage:
  cortex-backup [create] [-o FILE] [--include-caches] [--include PATH]...
      Save your home directory (and /root), and the list of the packages installed with apt, to FILE.
      Default: $DEFAULT_DIR/cortex-backup-<date>.tar.gz
      Caches (~/.cache, ~/.npm/_cacache) and the ~/storage link are left out unless --include-caches.
      Other paths are NOT saved: what you put into /usr/local or /opt, or changed in /etc. Add them
      with --include, as often as needed: cortex-backup create --include /usr/local --include /opt
  cortex-backup restore FILE [--yes] [--no-packages]
      Put the files from FILE back, those of its --include paths too. Existing files with the same
      name are overwritten. Then the packages that were installed with apt when the backup was made
      and are missing are installed again (after asking; --no-packages leaves them out).
  cortex-backup packages [--yes]
      Install the packages of the last restored backup that are missing.
  cortex-backup list [DIR]
      Show backups in DIR (default: $DEFAULT_DIR).
Environment: CORTEX_BACKUP_DIR changes the default directory.
EOF
}

die() {
    echo "cortex-backup: $*" >&2
    exit 1
}

# Runs a command as root, which apt and dpkg insist on (and the owners of the files outside the home
# directory need): your own user has sudo without a password
as_root() {
    if [ "$(id -u)" -eq 0 ] || ! command -v sudo >/dev/null 2>&1; then
        "$@"
    else
        sudo "$@"
    fi
}

# The packages installed with apt (not the ones they pulled in) and the apt sources of other vendors
# with their keys, kept in the home directory so that they are part of the backup
PKG_REL="home/.cortex/backup"
PKG_DIR="$ROOT/$PKG_REL"
INCLUDE_REL="$PKG_REL/include.list"

# A path as the archive has it: absolute, without "." and ".." (links in it stay), then relative to the root
in_root() {
    local p
    p="$(realpath -ms -- "$1")"
    case "$p" in "$ROOT"|"$ROOT"/*) p="${p#"$ROOT"}" ;; esac
    printf '%s' "${p#/}"
}

# Why a path (relative to the root, "usr/local") cannot be an --include path; nothing when it can.
# Restore asks too: a backup must not be able to replace the system itself.
include_refused() {
    case "$1" in
        "") echo "that is the whole system" ;;
        *[[:cntrl:]\\]*) echo "its name has a control character or a backslash" ;;
        ../*|*/..|*/../*|..) echo "it has '..' in it" ;;
        home|home/*|root|root/*) echo "it is always part of a backup" ;;
        proc|proc/*|sys|sys/*|dev|dev/*|run|run/*|tmp|tmp/*|var/run|var/run/*|var/tmp|var/tmp/*)
            echo "its files are made anew each time" ;;
        sdcard|sdcard/*|storage|storage/*|mnt|mnt/*|system|system/*|vendor|vendor/*|product|product/*|apex|apex/*|data|data/*)
            echo "it belongs to Android" ;;
        usr|usr/bin|usr/sbin|usr/lib|usr/libexec|usr/share|usr/include|bin|sbin|lib|lib32|lib64|var|var/lib)
            echo "Ubuntu's packages are there, which restore installs again; name what you added to it" ;;
        var/lib/dpkg|var/lib/dpkg/*|var/lib/apt|var/lib/apt/*|var/cache|var/cache/*)
            echo "it belongs to apt, and restore installs the packages again" ;;
    esac
}

ask() { # ask QUESTION DEFAULT(y|n): true for yes; $yes answers yes without asking
    local answer=""
    if [ "${yes:-0}" -eq 1 ]; then
        return 0
    fi
    if [ "$2" = y ]; then printf '%s [Y/n] ' "$1"; else printf '%s [y/N] ' "$1"; fi
    read -r answer || answer=""
    case "$answer" in
        y|Y|yes|YES) return 0 ;;
        "") [ "$2" = y ] ;;
        *) return 1 ;;
    esac
}

save_package_lists() {
    command -v apt-mark >/dev/null 2>&1 || return 0
    mkdir -p "$PKG_DIR" 2>/dev/null || return 0
    if ! apt-mark showmanual > "$PKG_DIR/packages.list.new" 2>/dev/null; then
        rm -f "$PKG_DIR/packages.list.new"
        return 0
    fi
    mv "$PKG_DIR/packages.list.new" "$PKG_DIR/packages.list"
    rm -rf "$PKG_DIR/apt"
    local f sub
    for f in "$ROOT"/etc/apt/sources.list.d/* "$ROOT"/etc/apt/keyrings/*; do
        [ -f "$f" ] || continue
        case "${f##*/}" in ubuntu.sources*|*.save|*.distUpgrade|.*) continue ;; esac # Cortex's own, apt's copies
        sub="${f#"$ROOT"/etc/apt/}"
        mkdir -p "$PKG_DIR/apt/${sub%/*}" && cp -p "$f" "$PKG_DIR/apt/$sub"
    done
    echo "Package list: $(wc -l < "$PKG_DIR/packages.list") packages installed with apt"
}

# Package names as apt-mark writes them (an architecture may follow); nothing that apt would take as an option
valid_packages() {
    grep -E '^[a-z0-9][a-z0-9+.-]*(:[a-z0-9-]+)?$' "$1"
}

# The packages of the backup that are not installed
missing_packages() {
    local native installed
    native="$(dpkg --print-architecture 2>/dev/null)"
    installed="$(dpkg-query -W -f='${Package} ${Architecture} ${db:Status-Abbrev}\n' 2>/dev/null |
        awk -v n="$native" '$3 ~ /^.i/ { print $1 ":" $2; if ($2 == n || $2 == "all") print $1 }')"
    valid_packages "$PKG_DIR/packages.list" | grep -Fxv -f <(printf '%s\n' "$installed") || true
}

# Puts back the apt sources of other vendors that are not there (after asking: they decide what apt installs)
restore_apt_sources() {
    local f sub new=()
    for f in "$PKG_DIR"/apt/sources.list.d/* "$PKG_DIR"/apt/keyrings/*; do
        [ -f "$f" ] && [ ! -L "$f" ] || continue
        sub="${f#"$PKG_DIR"/apt/}"
        case "${sub##*/}" in ""|.*|*/*) continue ;; esac
        [ -e "$ROOT/etc/apt/$sub" ] || new+=("$sub")
    done
    [ ${#new[@]} -gt 0 ] || return 0
    echo "The backup has apt sources and keys of other vendors that are not set up here:"
    printf '  /etc/apt/%s\n' "${new[@]}"
    if ask "Add them (apt then installs packages from them)?" n; then
        for sub in "${new[@]}"; do
            as_root mkdir -p "$ROOT/etc/apt/${sub%/*}" && as_root cp "$PKG_DIR/apt/$sub" "$ROOT/etc/apt/$sub" &&
                as_root chmod 644 "$ROOT/etc/apt/$sub"
        done
    fi
}

# Installs the packages of the backup that are missing: all at once, else one by one, so that one
# that is gone from the archive does not stop the others
restore_packages() {
    if [ ! -f "$PKG_DIR/packages.list" ]; then
        echo "No package list in $PKG_DIR (backups from Cortex 1.26.38 on have one)."
        return 0
    fi
    if ! command -v apt-get >/dev/null 2>&1 || ! command -v dpkg-query >/dev/null 2>&1; then
        echo "apt is not available here; the packages of the backup are listed in $PKG_DIR/packages.list"
        return 0
    fi
    restore_apt_sources
    local missing=()
    mapfile -t missing < <(missing_packages)
    if [ ${#missing[@]} -eq 0 ]; then
        echo "The packages of the backup are installed."
        return 0
    fi
    echo "${#missing[@]} packages of the backup are not installed: ${missing[*]}"
    if ! ask "Install them now?" y; then
        echo "Install them later with: cortex-backup packages"
        return 0
    fi
    as_root apt-get update || echo "cortex-backup: apt-get update failed; trying with the package lists there are" >&2
    if as_root apt-get install -y "${missing[@]}"; then
        echo "Installed the ${#missing[@]} packages of the backup."
        return 0
    fi
    echo "Installing them one by one..."
    local p failed=()
    for p in "${missing[@]}"; do
        as_root apt-get install -y "$p" || failed+=("$p")
    done
    if [ ${#failed[@]} -gt 0 ]; then
        echo "cortex-backup: these packages could not be installed: ${failed[*]}" >&2
        return 1
    fi
    echo "Installed the ${#missing[@]} packages of the backup."
}

do_create() {
    local out="" include_caches=0 includes=() path reason i covered
    while [ $# -gt 0 ]; do
        case "$1" in
            -o|--output)
                [ $# -ge 2 ] || die "$1 needs a file name"
                out="$2"
                shift 2
                ;;
            --include-caches) include_caches=1; shift ;;
            --include|--include=*)
                if [ "$1" = --include ]; then
                    [ $# -ge 2 ] || die "$1 needs a path"
                    path="$2"
                    shift 2
                else
                    path="${1#--include=}"
                    shift
                fi
                [ -n "$path" ] || die "--include needs a path"
                # As a path of Cortex's, without "." and ".." in it; links in it are left as they are
                path="$(in_root "$path")"
                reason="$(include_refused "$path")"
                [ -z "$reason" ] || die "/$path cannot be included: $reason"
                [ -e "$ROOT/$path" ] || [ -L "$ROOT/$path" ] || die "--include: /$path does not exist"
                includes+=("$path")
                ;;
            -h|--help) usage; exit 0 ;;
            *) die "unknown option: $1" ;;
        esac
    done

    if [ -z "$out" ]; then
        mkdir -p "$DEFAULT_DIR" 2>/dev/null || die "cannot create $DEFAULT_DIR"
        out="$DEFAULT_DIR/cortex-backup-$(date +%Y%m%d-%H%M%S).tar.gz"
    fi
    case "$out" in
        /*) ;;
        *) out="$PWD/$out" ;;
    esac
    [ -e "$out" ] && die "$out already exists"
    mkdir -p "$(dirname "$out")" 2>/dev/null || die "cannot create the folder for $out"

    local paths=()
    [ -d "$ROOT/home" ] && paths+=(home)
    [ -d "$ROOT/root" ] && paths+=(root)
    [ ${#paths[@]} -gt 0 ] || die "nothing to back up"

    # Each path once: "--include /opt --include /opt/app" is /opt
    local wanted=("${includes[@]}")
    includes=()
    for path in "${wanted[@]}"; do
        covered=0
        for i in "${wanted[@]}"; do
            case "$path" in "$i"/*) covered=1 ;; esac
        done
        for i in "${includes[@]}"; do
            [ "$path" = "$i" ] && covered=1
        done
        [ "$covered" -eq 1 ] || includes+=("$path")
    done
    for path in "${includes[@]}"; do
        [ -L "$ROOT/$path" ] && echo "Note: /$path is a link to $(readlink "$ROOT/$path"); the link is saved, not what it points to."
    done

    local excludes=(--exclude="home/backups")
    if [ "$include_caches" -eq 0 ]; then
        excludes+=(--exclude="home/.cache" --exclude="home/.npm/_cacache" --exclude="home/storage" --exclude="root/.cache")
    fi

    save_package_lists
    rm -f "$ROOT/$INCLUDE_REL"
    if [ ${#includes[@]} -gt 0 ]; then
        [ -d "$ROOT/home" ] && mkdir -p "$PKG_DIR" && printf '%s\n' "${includes[@]}" > "$ROOT/$INCLUDE_REL" ||
            die "cannot write $ROOT/$INCLUDE_REL"
        paths+=("${includes[@]}")
    fi
    echo "Backing up$(printf ' /%s' "${paths[@]}") ..."
    local partial="$out.partial" rc=0
    # The archive itself, when it is written into one of the folders it saves
    excludes+=(--anchored --no-wildcards --exclude="$(in_root "$partial")")
    tar -C "$ROOT" -czf "$partial" "${excludes[@]}" -- "${paths[@]}" || rc=$?
    # 1: a file changed while tar read it (a program is writing to it). The archive is complete.
    if [ "$rc" -gt 1 ]; then
        rm -f "$partial"
        die "tar failed, no backup was written"
    fi
    if ! tar -tzf "$partial" >/dev/null 2>&1 || { [ ${#includes[@]} -gt 0 ] && ! check_archive_paths "$partial"; }; then
        rm -f "$partial"
        die "the archive failed its integrity check, no backup was written"
    fi
    mv "$partial" "$out" || die "could not move the archive to $out"
    echo "Backup written: $out ($(du -h "$out" 2>/dev/null | cut -f1))"
    echo "Saved:$(printf ' /%s' "${paths[@]}"). Other paths are not saved$([ ${#includes[@]} -gt 0 ] || printf ' (such as /usr/local, /opt and /etc)'); add them with --include PATH."
}

# The --include paths of a backup, in archive_includes
read_archive_includes() {
    local entry
    archive_includes=()
    while IFS= read -r entry; do
        [ -n "$entry" ] && archive_includes+=("$entry")
    done < <(tar -xzOf "$1" "$INCLUDE_REL" 2>/dev/null)
}

# Every entry must be home/..., root/... or in one of the paths the backup was made with (--include),
# without ".." - an archive from elsewhere must not be able to write outside the directories it is
# meant to restore.
check_archive_paths() {
    local file="$1" entry include reason known bad=0
    read_archive_includes "$file"
    for include in "${archive_includes[@]}"; do
        reason="$(include_refused "$include")"
        [ -z "$reason" ] || { echo "cortex-backup: refusing /$include: $reason" >&2; bad=1; }
    done
    while IFS= read -r entry; do
        case "$entry" in
            home|home/*|root|root/*) ;;
            *)
                known=0
                for include in "${archive_includes[@]}"; do
                    case "${entry%/}" in "$include"|"$include"/*) known=1; break ;; esac
                done
                [ "$known" -eq 1 ] || { echo "cortex-backup: refusing entry outside home/ and root/: $entry" >&2; bad=1; }
                ;;
        esac
        case "/$entry/" in
            */../*) echo "cortex-backup: refusing entry with '..': $entry" >&2; bad=1 ;;
        esac
    done < <(LC_ALL=C.UTF-8 tar -tzf "$file" 2>/dev/null)
    return $bad
}

do_restore() {
    local file="" packages=1
    yes=0
    while [ $# -gt 0 ]; do
        case "$1" in
            --yes|-y) yes=1; shift ;;
            --no-packages) packages=0; shift ;;
            -h|--help) usage; exit 0 ;;
            -*) die "unknown option: $1" ;;
            *) [ -z "$file" ] || die "only one backup file can be restored at a time"; file="$1"; shift ;;
        esac
    done
    [ -n "$file" ] || die "restore needs a backup file"
    [ -f "$file" ] || die "$file does not exist"
    tar -tzf "$file" >/dev/null 2>&1 || die "$file is not a valid .tar.gz archive"
    check_archive_paths "$file" || die "$file is not a Cortex backup (or is unsafe), nothing was restored"

    printf 'This overwrites files in %s/home and %s/root with the ones from the backup.\n' "$ROOT" "$ROOT"
    if [ ${#archive_includes[@]} -gt 0 ]; then
        echo "The backup was made with --include: this also overwrites files in"
        printf '  /%s\n' "${archive_includes[@]}"
    fi
    if ! ask "Continue?" n; then
        echo "Cancelled."
        exit 1
    fi

    # An older list must not stay when this backup has none
    rm -f "$ROOT/$INCLUDE_REL"
    local excludes=() include
    for include in "${archive_includes[@]}"; do
        excludes+=(--exclude="$include")
    done
    tar -C "$ROOT" -xzpf "$file" --no-same-owner --anchored --no-wildcards "${excludes[@]}" ||
        die "extraction failed (the backup may be incomplete)"
    # The rest with the owners it had
    if [ ${#archive_includes[@]} -gt 0 ]; then
        as_root tar -C "$ROOT" -xzpf "$file" --same-owner --no-wildcards -- "${archive_includes[@]}" ||
            die "extraction of$(printf ' /%s' "${archive_includes[@]}") failed"
    fi
    echo "Restored $file"
    # The packages, when this backup has their list
    if [ "$packages" -eq 1 ] && tar -tzf "$file" 2>/dev/null | grep -qx "$PKG_REL/packages.list"; then
        restore_packages || echo "cortex-backup: try again with: cortex-backup packages" >&2
    fi
    echo "Run 'reload' or open a new session to pick up restored shell settings."
}

do_packages() {
    yes=0
    while [ $# -gt 0 ]; do
        case "$1" in
            --yes|-y) yes=1; shift ;;
            -h|--help) usage; exit 0 ;;
            *) die "unknown option: $1" ;;
        esac
    done
    restore_packages
}

do_list() {
    local dir="${1:-$DEFAULT_DIR}"
    [ -d "$dir" ] || die "$dir does not exist"
    local found=0 f
    for f in "$dir"/cortex-backup-*.tar.gz; do
        [ -e "$f" ] || continue
        found=1
        ls -lh "$f" 2>/dev/null | awk '{print $5, $6, $7, $8, $9}'
    done
    [ "$found" -eq 1 ] || echo "No backups in $dir"
}

cmd="${1:-create}"
case "$cmd" in
    create) shift; do_create "$@" ;;
    restore) shift; do_restore "$@" ;;
    packages) shift; do_packages "$@" ;;
    list) shift; do_list "$@" ;;
    -h|--help|help) usage ;;
    -*) do_create "$@" ;;
    *) die "unknown command: $cmd (try --help)" ;;
esac
