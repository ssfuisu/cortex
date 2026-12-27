#!/usr/bin/env bash
# Tests the support for static Go programs: the code that is added to their file (app/src/main/cpp/
# gosys, hook/go_programs.c) so that they see Ubuntu's paths and can start Ubuntu's programs.
#
# It builds a static AArch64 Go program (tests/go/gotest), a small root file system (Ubuntu's own
# bash, libtinfo6, libc6 and libgcc-s1 for arm64, the hook and a C program) and
# runs the Go program in it with qemu-user, after the hook's own code has patched it, and compares
# what it sees with tests/go/expected.txt. Also checked: that the patch is made once, that it is
# replaced when the added code changes, that the Go versions of the supported range are patched
# and that programs which are not Go are left alone.
#
# Needs: go, gcc, aarch64-linux-gnu-gcc, qemu-aarch64 (qemu-user), curl or apt access to
# ports.ubuntu.com, and root (or sudo) to register the qemu handler with the kernel and to make
# /system/bin/true. Without them the test is skipped, unless CORTEX_REQUIRE_GO_TESTS=1.
#
#   CORTEX_GO_TEST_VERSIONS="1.19.13 1.23.12"   more Go versions to build the program with
#   CORTEX_GO_TEST_DEBS=dir                     where the arm64 packages are kept between runs
set -uo pipefail

here=$(cd "$(dirname "$0")/../.." && pwd)
require=${CORTEX_REQUIRE_GO_TESTS:-0}
SUDO=""
[ "$(id -u)" = 0 ] || SUDO="sudo"

skip() {
  echo "SKIPPED: $*"
  [ "$require" = 1 ] && { echo "(required by CORTEX_REQUIRE_GO_TESTS=1)"; exit 1; }
  exit 0
}

for tool in go gcc aarch64-linux-gnu-gcc qemu-aarch64 dpkg-deb apt-get readelf; do
  command -v "$tool" >/dev/null 2>&1 || skip "$tool is not installed"
done

# Programs started by programs under qemu (bash starting the C program) need the kernel to know
# that AArch64 files are run by qemu
ensure_binfmt() {
  [ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ] && return 0
  if [ ! -e /proc/sys/fs/binfmt_misc/register ]; then
    $SUDO mount -t binfmt_misc none /proc/sys/fs/binfmt_misc 2>/dev/null || return 1
  fi
  # The registration of Ubuntu's package keeps argv[0], which a program started by the runner needs
  if [ -r /usr/lib/binfmt.d/qemu-aarch64.conf ]; then
    $SUDO tee /proc/sys/fs/binfmt_misc/register < /usr/lib/binfmt.d/qemu-aarch64.conf >/dev/null 2>&1
    [ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ] && return 0
  fi
  local q
  q=$(command -v qemu-aarch64)
  printf ':qemu-aarch64:M::\\x7fELF\\x02\\x01\\x01\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x02\\x00\\xb7\\x00:\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\x00\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xfe\\xff\\xff\\xff:%s:\n' "$q" \
    | $SUDO tee /proc/sys/fs/binfmt_misc/register >/dev/null 2>&1
  [ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]
}
ensure_binfmt || skip "cannot register qemu-aarch64 with binfmt_misc (needs root)"

work=$(mktemp -d "${TMPDIR:-/tmp}/cortex-go-test.XXXXXX")
made_host_program=0
cleanup() {
  [ "$made_host_program" = 1 ] && $SUDO rm -f /system/bin/true && $SUDO rmdir /system/bin /system 2>/dev/null
  rm -rf "$work"
}
trap cleanup EXIT

passed=0
failed=0
ok() { passed=$((passed + 1)); echo "  ok    $1"; }
bad() { failed=$((failed + 1)); echo "  FAIL  $1"; }
check() { # name, then a command that succeeds when the check does
  local name=$1
  shift
  if "$@" >/dev/null 2>&1; then ok "$name"; else bad "$name"; fi
}

echo "== building"
"$here/scripts/build-gosys.sh" || { echo "the added code did not build"; exit 1; }
hook=$work/libcortex-hook.so
aarch64-linux-gnu-gcc -std=gnu11 -shared -fPIC -O2 -fno-delete-null-pointer-checks -w -Wl,-z,max-page-size=16384 -Wl,-Bsymbolic-functions -o "$hook" "$here/app/src/main/cpp/cortex-hook.c" -ldl \
  || { echo "the hook did not build"; exit 1; }
gcc -std=gnu11 -O1 -w -o "$work/gopatch" "$here/tests/go/gopatch.c" -ldl -lpthread || { echo "gopatch did not build"; exit 1; }

# The same program built as an older Cortex would have: another code in the file, to be replaced
old=$work/oldtree
mkdir -p "$old/scripts" "$old/tests" "$old/app/src/main"
cp -r "$here/app/src/main/cpp" "$old/app/src/main/"
cp "$here/scripts/build-gosys.sh" "$old/scripts/"
cp -r "$here/tests/go" "$old/tests/"
sed -i 's/#define SLOT_PATH_CAP 4096u/#define SLOT_PATH_CAP 4000u/' "$old/app/src/main/cpp/gosys/gosys.c"
"$old/scripts/build-gosys.sh" >/dev/null && gcc -std=gnu11 -O1 -w -o "$work/gopatch-old" "$old/tests/go/gopatch.c" -ldl -lpthread \
  || { echo "the older code did not build"; exit 1; }

build_go() { # output, then the toolchain ("" for the installed one) and extra go build flags
  local out=$1 tc=$2
  shift 2
  (cd "$here/tests/go/gotest" && GOTOOLCHAIN=${tc:+go$tc} GOFLAGS=-mod=mod CGO_ENABLED=0 GOOS=linux GOARCH=arm64 \
    go build -trimpath "$@" -o "$out" .)
}
build_go_for() { # GOOS, output, then the toolchain and extra go build flags
  local os=$1 out=$2 tc=$3
  shift 3
  (cd "$here/tests/go/gotest" && GOTOOLCHAIN=${tc:+go$tc} GOFLAGS=-mod=mod CGO_ENABLED=0 GOOS=$os GOARCH=arm64 \
    go build -trimpath "$@" -o "$out" .)
}
build_go "$work/gotest" "" -ldflags "-s -w" || { echo "the Go program did not build"; exit 1; }
build_go "$work/gotest-symbols" "" || { echo "the Go program did not build"; exit 1; }

echo "== the file system"
debs=${CORTEX_GO_TEST_DEBS:-$work/debs}
if ! ls "$debs"/bash_*_arm64.deb >/dev/null 2>&1 || ! ls "$debs"/libc6_*_arm64.deb >/dev/null 2>&1; then
  mkdir -p "$debs/state/lists/partial" "$debs/cache/archives/partial"
  echo "deb [arch=arm64] http://ports.ubuntu.com/ubuntu-ports resolute main" > "$debs/src.list"
  : > "$debs/status"
  apt_opts=(-o Dir::State="$debs/state" -o Dir::State::status="$debs/status" -o Dir::Cache="$debs/cache"
    -o Dir::Etc::SourceList="$debs/src.list" -o Dir::Etc::SourceParts=/dev/null -o APT::Architecture=arm64
    -o APT::Architectures=arm64 -o Debug::NoLocking=1 -o Acquire::Retries=3 -o APT::Sandbox::User=root)
  apt-get "${apt_opts[@]}" update -qq >/dev/null 2>&1 \
    && (cd "$debs" && apt-get "${apt_opts[@]}" download bash libtinfo6 libc6 libgcc-s1 >/dev/null 2>&1) \
    || skip "cannot download Ubuntu's arm64 packages"
fi
root=$work/rootfs
mkdir -p "$root/etc" "$root/tmp" "$root/home/user" "$root/usr/lib" "$root/lib/aarch64-linux-gnu"
for d in "$debs"/bash_*_arm64.deb "$debs"/libtinfo6_*_arm64.deb "$debs"/libc6_*_arm64.deb "$debs"/libgcc-s1_*_arm64.deb; do
  dpkg-deb -x "$d" "$root"
done
for f in libc.so.6 libm.so.6 libdl.so.2 libgcc_s.so.1; do
  if [ -e "$root/usr/lib/aarch64-linux-gnu/$f" ]; then
    cp -L "$root/usr/lib/aarch64-linux-gnu/$f" "$root/lib/aarch64-linux-gnu/"
  fi
done
cp -L "$root/usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1" "$root/lib/ld-linux-aarch64.so.1"
ln -sfn usr/bin "$root/bin"
ln -sf bash "$root/usr/bin/sh"
cp "$hook" "$root/usr/lib/libcortex-hook.so"
echo 'PRETTY_NAME="Fake Ubuntu 26.04"' > "$root/etc/os-release"
printf 'nameserver 8.8.8.8\n' > "$root/etc/resolv.conf"
printf '127.0.0.1 localhost\n10.9.8.7 fake.example\n' > "$root/etc/hosts"
cat > "$work/hello.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    printf("hello argc=%d argv0=%s", argc, argv[0]);
    for (int i = 1; i < argc; i++) printf(" [%s]", argv[i]);
    printf(" root=%s", getenv("CORTEX_ROOT") ? "set" : "unset");
    FILE *f = fopen("/etc/os-release", "r");
    char line[128] = "?";
    if (f) { if (!fgets(line, sizeof line, f)) line[0] = 0; fclose(f); }
    for (char *p = line; *p; p++) if (*p == '\n') *p = 0;
    printf(" os=%s\n", line);
    return 3;
}
EOF
aarch64-linux-gnu-gcc -O2 -o "$root/usr/bin/hello" "$work/hello.c"

# A program "of Android's": started without the hook in its environment
if [ ! -e /system/bin/true ] && $SUDO mkdir -p /system/bin 2>/dev/null && $SUDO ln -sf "$(command -v true)" /system/bin/true 2>/dev/null; then
  made_host_program=1
fi
expected=$work/expected.txt
cp "$here/tests/go/expected.txt" "$expected"
host_program=""
if [ -e /system/bin/true ]; then host_program=/system/bin/true; else sed -i '/^exec-host=/d' "$expected"; fi

# A run takes a second or two. qemu-user sometimes hangs when a program with several threads (every
# Go program) forks, a fault of the emulator, so a run that times out is made again
raw_run() {
  (cd "$root/home/user" && env -i CORTEX_ROOT="$root" PATH=/usr/bin:/bin HOME=/home/user GOTEST_HOST_PROGRAM="$host_program" timeout 120 "$@" 2>&1)
}
raw_via_hook() { # bash with the hook loaded starts the program, as a session of Cortex does
  (cd "$root/home/user" && env -i CORTEX_ROOT="$root" PATH=/usr/bin:/bin HOME=/home/user GOTEST_HOST_PROGRAM="$host_program" \
    timeout 120 "$root/lib/ld-linux-aarch64.so.1" --preload "$root/usr/lib/libcortex-hook.so" \
    --library-path "$root/lib/aarch64-linux-gnu:$root/usr/lib/aarch64-linux-gnu" "$root/usr/bin/bash" -c "cd /home/user; $1" 2>&1)
}
retrying() {
  local i out rc
  for i in 1 2 3; do
    out=$("$@")
    rc=$?
    [ "$rc" != 124 ] && break
    echo "  (a run timed out, qemu-user hangs now and then: try $i of 3)" >&2
  done
  printf '%s\n' "$out"
}
run_in_root() { retrying raw_run "$@"; }
via_hook() { retrying raw_via_hook "$1" | grep -v "cannot be preloaded"; }
same_as_expected() { diff -u "$expected" - ; }
hash_of() { sha256sum "$1" | cut -d' ' -f1; }
# Copies a program with other data written over the start of its largest padding between two
# segments (what a program linked with its section headers there looks like, #118)
pad_with_data() { # input, output, bytes of other data at the start of the largest padding; prints where it is and how long
  python3 - "$1" "$2" "$3" <<'EOF3'
import os, struct, sys
d = bytearray(open(sys.argv[1], "rb").read())
n = int(sys.argv[3])
phoff, = struct.unpack_from("<Q", d, 32)
phentsize, phnum = struct.unpack_from("<HH", d, 54)
segs = []
for i in range(phnum):
    t, fl, off, va, pa, fsz, msz, al = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
    if t == 1:
        segs.append((va, off, fsz))
segs.sort()
best = max(((b[1] - (a[1] + a[2])), a[1] + a[2], b[1]) for a, b in zip(segs, segs[1:]))
start, end = best[1], best[2]
assert best[0] > n and all(x == 0 for x in d[start:end])
for i in range(n):
    d[start + i] = 0 if i % 5 == 3 else (i * 7 + 1) % 251 + 1
d[start + n - 1] = 0x5a
open(sys.argv[2], "wb").write(d)
os.chmod(sys.argv[2], 0o755)
print(start, n, end - start)
EOF3
}
# Copies a program with other data in all of its paddings, but for the last bytes of each
fill_paddings() { # input, output, how many bytes stay zero
  python3 - "$1" "$2" "$3" <<'EOF3'
import os, struct, sys
d = bytearray(open(sys.argv[1], "rb").read())
phoff, = struct.unpack_from("<Q", d, 32)
phentsize, phnum = struct.unpack_from("<HH", d, 54)
segs = []
for i in range(phnum):
    t, fl, off, va, pa, fsz, msz, al = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
    if t == 1:
        segs.append((va, off, fsz))
segs.sort()
for a, b in zip(segs, segs[1:]):
    for i in range(a[1] + a[2], b[1] - int(sys.argv[3])):
        if d[i] == 0:
            d[i] = 0x5a
open(sys.argv[2], "wb").write(d)
os.chmod(sys.argv[2], 0o755)
EOF3
}
# Where the added code is: "padding", "end" (a segment of its own at the end of the file) or "none"
code_is_in() {
  python3 - "$1" <<'EOF3'
import struct, sys
d = open(sys.argv[1], "rb").read()
phoff, = struct.unpack_from("<Q", d, 32)
phentsize, phnum = struct.unpack_from("<HH", d, 54)
where, last = "none", -1
for i in range(phnum):
    t, fl, off, va, pa, fsz, msz, al = struct.unpack_from("<IIQQQQQQ", d, phoff + i * phentsize)
    if t != 1:
        continue
    assert va > last and va % al == off % al, "the segments are not in order, or not aligned"
    last = va + msz - 1
    if d[off + fsz - 64:off + fsz - 56] == b"CXGOEND1":
        assert fl == 5
        where = "end" if off + fsz == len(d) else "padding"
print(where)
EOF3
}
# How long the paddings of a program are is chance (the size of its code): the file keeps its size when
# one of them holds the code
size_is_right() { # file, its size before
  case $(code_is_in "$1") in
    padding) test "$(stat -c %s "$1")" = "$2" ;;
    end) test "$(stat -c %s "$1")" -gt "$2" ;;
    *) false ;;
  esac
}

echo "== the program without the patch"
run_in_root "$work/gotest" > "$work/plain.out"
check "the plain program does not see the file system (the control)" grep -q 'stat-hello=ERR' "$work/plain.out"

echo "== the patch"
cp "$work/gotest" "$work/patched"
before=$(hash_of "$work/patched")
mtime=$(stat -c %Y "$work/patched")
size=$(stat -c %s "$work/patched")
"$work/gopatch" "$root" "$work/patched" >/dev/null
check "the file changed" test "$(hash_of "$work/patched")" != "$before"
check "the file keeps its size" size_is_right "$work/patched" "$size"
check "the file keeps its time" test "$(stat -c %Y "$work/patched")" = "$mtime"
check "the call site is a branch now" bash -c "aarch64-linux-gnu-objdump -d '$work/patched' 2>/dev/null | grep -B1 -E 'cmn\s+x0, #0xfff' | grep -q -E '\sb\s+0x'"
run_in_root "$work/patched" | same_as_expected > "$work/diff.out" 2>&1
check "the program sees the file system and starts its programs" test ! -s "$work/diff.out"
[ -s "$work/diff.out" ] && sed 's/^/        /' "$work/diff.out" | head -30

once=$(hash_of "$work/patched")
"$work/gopatch" "$root" "$work/patched" >/dev/null
check "a second patch changes nothing" test "$(hash_of "$work/patched")" = "$once"

# Ninety-six goroutines read two hundred files, each its own. The scratch memory for the rewritten
# paths was shared by sixteen slots in turn, and a thread that had not run for a moment found
# another call's path in its slot: `go build` opened other files than it asked for.
stress_out=$(run_in_root "$work/patched" stress | tail -n 1)
check "many calls at once each get the file they asked for" bash -c "[[ '$stress_out' == 'stress=ok'* ]]"
[[ "$stress_out" == 'stress=ok'* ]] || echo "        $stress_out"

# More goroutines than slots start a program at once: the slot of a path that a vfork child passed to
# a successful execve is given back when its goroutine goes on, so that all of them finish
exec_out=$(run_in_root "$work/patched" execstress | tail -n 1)
check "more programs started at once than there are slots all start" bash -c "[[ '$exec_out' == 'execstress=ok'* ]]"
[[ "$exec_out" == 'execstress=ok'* ]] || echo "        $exec_out"

# CORTEX_NO_GOSYS=1: the program as it was built, and the code comes back with the next start
CORTEX_NO_GOSYS=1 "$work/gopatch" "$root" "$work/patched" >/dev/null
check "CORTEX_NO_GOSYS takes the code out again, exactly" test "$(hash_of "$work/patched")" = "$before"
check "and the file keeps its size and time" bash -c "test \"\$(stat -c %s '$work/patched')\" = '$size' && test \"\$(stat -c %Y '$work/patched')\" = '$mtime'"
CORTEX_NO_GOSYS=1 "$work/gopatch" "$root" "$work/patched" >/dev/null
check "and with it set nothing is added" test "$(hash_of "$work/patched")" = "$before"
CORTEX_NO_GOSYS=0 "$work/gopatch" "$root" "$work/patched" >/dev/null
check "CORTEX_NO_GOSYS=0 does not switch it off" test "$(hash_of "$work/patched")" = "$once"

cp "$work/gotest-symbols" "$work/patched-symbols"
"$work/gopatch" "$root" "$work/patched-symbols" >/dev/null
run_in_root "$work/patched-symbols" | same_as_expected > "$work/diff.out" 2>&1
check "a program with its symbols works as well" test ! -s "$work/diff.out"

echo "== the hook patches a program when it starts it"
cp "$work/gotest" "$root/usr/bin/gotest"
before=$(hash_of "$root/usr/bin/gotest")
via_hook "/usr/bin/gotest" | same_as_expected > "$work/diff.out" 2>&1
check "bash starts the plain program and it sees the file system" test ! -s "$work/diff.out"
[ -s "$work/diff.out" ] && sed 's/^/        /' "$work/diff.out" | head -30
check "the hook patched the file" test "$(hash_of "$root/usr/bin/gotest")" != "$before"
once=$(hash_of "$root/usr/bin/gotest")
via_hook "/usr/bin/gotest" >/dev/null
check "starting it again does not change it" test "$(hash_of "$root/usr/bin/gotest")" = "$once"

echo "== who the program is, and who owns the files (#126)"
# As on a phone: a user of its own that the kernel knows and Ubuntu does not (a root file system that
# this user owns, when the test runs as root)
idroot=$work/idroot
cp -a "$root" "$idroot"
printf 'root:x:0:0:root:/root:/bin/bash\ncortex:x:1000:1000::/home/user:/bin/bash\n' > "$idroot/etc/passwd"
as_app=()
if [ "$(id -u)" = 0 ] && command -v setpriv >/dev/null 2>&1; then
  as_app=(setpriv --reuid 10234 --regid 10234 --clear-groups)
  chown -R 10234:10234 "$idroot"
  chmod 755 "$work"
fi
cp "$work/gotest" "$idroot/usr/bin/gotest"
"$work/gopatch" "$idroot" "$idroot/usr/bin/gotest" >/dev/null
raw_ids() { # CORTEX_IDS=... or nothing
  (cd "$idroot/home/user" && "${as_app[@]}" env -i CORTEX_ROOT="$idroot" PATH=/usr/bin:/bin "$@" timeout 120 "$idroot/usr/bin/gotest" ids 2>&1)
}
cat > "$work/ids.want" <<'EOF'
start=0 0 0 0 [0]
user=root /root
owner=0:0 open 0:0
owner-home=1000:1000 open 1000:1000
owner-home-relative=1000:1000 open 1000:1000
owner-relative=0:0 open 0:0
chown=<nil>
owner-chowned=33:34 open 33:34
fchown=<nil>
owner-fchowned=0:7 open 0:7
lchown-back=<nil>
owner-back=0:0 open 0:0
chown-missing=true
child=shown=1000 1000 1000 1000 [1000 27] exit=0
parent=0 0 0 0 [0]
child-plain=shown=0 0 0 0 [0] exit=0
child-own-env=shown=0 0 0 0 [0] exit=0
setgroups=<nil>
setgid=<nil>
setuid=<nil>
changed=1000 1000 1000 1000 [1000 27 5]
setuid-back=operation not permitted
owner-user=1000:1000 open 1000:1000
owner-user-dir=1000:1000 open 1000:1000
chown-others=true
chgrp-own=<nil>
owner-chgrp=1000:27 open 1000:27
child-of-changed=shown=1000 1000 1000 1000 [1000 27 5] exit=0
EOF
retrying raw_ids | grep -v "cannot be preloaded" | diff -u "$work/ids.want" - > "$work/diff.out" 2>&1
check "a Go program is root of the rootfs, may be another user, and sees and sets the owners of files" test ! -s "$work/diff.out"
[ -s "$work/diff.out" ] && sed 's/^/        /' "$work/diff.out" | head -40
out=$(retrying raw_ids CORTEX_IDS=1000,1000,1000:1000,1000,1000:1000,27 | sed -n 1,2p)
check "and the user it was started as (CORTEX_IDS)" test "$out" = "start=1000 1000 1000 1000 [1000 27]
user=cortex /home/user"
# A static C program, through the runner: what it starts is who it is by then, whatever its environment says
cat > "$work/idexec.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
static void start(void) {
    int st;
    pid_t p = fork();
    if (p == 0) {
        execl("/usr/bin/bash", "bash", "-c", "echo $UID $EUID", (char *)0);
        _exit(1);
    }
    waitpid(p, &st, 0);
}
int main(void) {
    start();
    setenv("CORTEX_IDS", "5,5,5:5,5,5", 1);
    start();
    if (setgid(1000) || setuid(1000)) return 1;
    start();
    unsetenv("CORTEX_IDS");
    start();
    return 0;
}
EOF
# shellcheck disable=SC2086
runner_flags="-std=gnu11 -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -fvisibility=hidden -O2 -mgeneral-regs-only -fPIC -shared -nostdlib -Wl,-e,_start -Wl,-Bsymbolic -Wl,--no-undefined -Wl,-z,max-page-size=16384"
if aarch64-linux-gnu-gcc $runner_flags -w -o "$idroot/libcortex-exec.so" "$here/app/src/main/cpp/cortex-exec.c" &&
   aarch64-linux-gnu-gcc -O2 -static -o "$idroot/usr/bin/idexec" "$work/idexec.c"; then
  raw_idexec() {
    (cd "$idroot/home/user" && "${as_app[@]}" env -i CORTEX_ROOT="$idroot" PATH=/usr/bin:/bin CORTEX_EXEC_BIN="$idroot/usr/bin/idexec" timeout 120 "$idroot/libcortex-exec.so" idexec 2>&1)
  }
  out=$(retrying raw_idexec | grep -v "cannot be preloaded")
  check "a static C program's ids are those of the programs it starts" test "$out" = "0 0
0 0
1000 1000
1000 1000"
  [ "$out" = "0 0
0 0
1000 1000
1000 1000" ] || echo "$out" | sed 's/^/        /'
  # and one in /dev/shm, which is the rootfs's /tmp/shm
  cat > "$work/shmexec.c" <<'EOF'
#include <stdio.h>
#include <unistd.h>
int main(void) {
    execl("/dev/shm/hello", "hello", "from-shm", (char *)0);
    perror("execl");
    return 1;
}
EOF
  mkdir -p "$idroot/tmp/shm" && cp "$idroot/usr/bin/hello" "$idroot/tmp/shm/hello" && chmod -R a+rX "$idroot/tmp/shm" &&
    aarch64-linux-gnu-gcc -O2 -static -o "$idroot/usr/bin/shmexec" "$work/shmexec.c" || bad "shmexec did not build"
  raw_shmexec() {
    (cd "$idroot/home/user" && "${as_app[@]}" env -i CORTEX_ROOT="$idroot" PATH=/usr/bin:/bin CORTEX_EXEC_BIN="$idroot/usr/bin/shmexec" timeout 120 "$idroot/libcortex-exec.so" shmexec 2>&1)
  }
  out=$(retrying raw_shmexec | grep -v "cannot be preloaded")
  check "a static C program starts a program in /dev/shm" bash -c '[[ "$1" == "hello argc=2 argv0=hello [from-shm]"* ]]' sh "$out"
  [[ "$out" == "hello argc=2 argv0=hello [from-shm]"* ]] || echo "$out" | sed 's/^/        /'
else
  bad "the static C program or the runner did not build"
fi
rm -rf "$idroot"

echo "== a Go program built for Android (GOOS=android)"
# Its file is a PIE that asks for Android's own linker (/system/bin/linker64), so it looks like a
# dynamic program to the kernel and to the hook, though it has no C library and makes its own system
# calls as every Go program does. It has to get the code like the static ones (#42: `gh` built this
# way could not start `git`: the kernel looked for git's interpreter in Android's files).
if ! go tool dist list 2>/dev/null | grep -qx android/arm64; then
  echo "  skip  GOOS=android (this Go toolchain has no android/arm64)"
elif build_go_for android "$work/gotest-android" "" -ldflags "-s -w" 2>"$work/android-build.err"; then
  check "the program asks for Android's linker, and is a PIE" bash -c "readelf -lh '$work/gotest-android' | grep -q 'interpreter: /system/bin/linker64' && readelf -h '$work/gotest-android' | grep -q 'Type:.*DYN'"
  cp "$work/gotest-android" "$root/usr/bin/gotest-android"
  before=$(hash_of "$root/usr/bin/gotest-android")
  via_hook "/usr/bin/gotest-android" | same_as_expected > "$work/diff.out" 2>&1
  check "bash starts it and it sees the file system and starts its programs" test ! -s "$work/diff.out"
  [ -s "$work/diff.out" ] && sed 's/^/        /' "$work/diff.out" | head -30
  check "the hook patched the file" test "$(hash_of "$root/usr/bin/gotest-android")" != "$before"
  if [ "$(hash_of "$root/usr/bin/gotest-android")" = "$before" ]; then
    readelf -lh "$work/gotest-android" 2>&1 | sed 's/^/        /' | head -45
    cp "$work/gotest-android" "$work/diag-android"
    "$work/gopatch" "$root" "$work/diag-android" 2>&1 | sed 's/^/        /' || true
  fi
  once=$(hash_of "$root/usr/bin/gotest-android")
  via_hook "/usr/bin/gotest-android" >/dev/null
  check "starting it again does not change it" test "$(hash_of "$root/usr/bin/gotest-android")" = "$once"
  CORTEX_NO_GOSYS=1 "$work/gopatch" "$root" "$root/usr/bin/gotest-android" >/dev/null
  check "CORTEX_NO_GOSYS takes the code out again, exactly" test "$(hash_of "$root/usr/bin/gotest-android")" = "$before"
  # posix_spawn() is the other way a program starts another (system(), popen(), Python's subprocess)
  cat > "$work/spawner.c" <<'EOF'
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
extern char **environ;
int main(int argc, char **argv) {
    pid_t pid;
    int rc = posix_spawn(&pid, argv[1], NULL, NULL, argv + 1, environ);
    if (rc) { printf("spawn failed: %d\n", rc); return 1; }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}
EOF
  aarch64-linux-gnu-gcc -O2 -o "$root/usr/bin/spawner" "$work/spawner.c"
  cp "$work/gotest-android" "$root/usr/bin/gotest-android2"
  before=$(hash_of "$root/usr/bin/gotest-android2")
  via_hook "/usr/bin/spawner /usr/bin/gotest-android2" | same_as_expected > "$work/diff.out" 2>&1
  check "posix_spawn starts it and it sees the file system and starts its programs" test ! -s "$work/diff.out"
  [ -s "$work/diff.out" ] && sed 's/^/        /' "$work/diff.out" | head -30
  check "and the hook patched the file" test "$(hash_of "$root/usr/bin/gotest-android2")" != "$before"
else
  bad "the test program builds for GOOS=android"
  sed 's/^/        /' "$work/android-build.err" | head -10
fi

echo "== a Go program without the build ID note (#112)"
# Antigravity has none: Go programs are told by their build information as well. The note's name is
# changed here, which is what a program linked without it looks like to the hook.
cp "$work/gotest" "$work/nonote"
python3 - "$work/nonote" <<'EOF2'
import struct, sys
f = open(sys.argv[1], "r+b")
d = f.read(64)
phoff, phentsize, phnum = struct.unpack_from("<Q", d, 32)[0], struct.unpack_from("<H", d, 54)[0], struct.unpack_from("<H", d, 56)[0]
for i in range(phnum):
    f.seek(phoff + i * phentsize)
    t, _, off, _, _, filesz = struct.unpack("<IIQQQQ", f.read(40))
    if t == 4:
        f.seek(off + 12)
        if f.read(3) == b"Go\0":
            f.seek(off + 12)
            f.write(b"No\0")
EOF2
check "the program has no Go note now" bash -c "! readelf -nW '$work/nonote' 2>/dev/null | grep -q 'Owner *Go'"
before=$(hash_of "$work/nonote")
"$work/gopatch" "$root" "$work/nonote" >/dev/null
check "the hook patches it all the same" test "$(hash_of "$work/nonote")" != "$before"
run_in_root "$work/nonote" | same_as_expected > "$work/diff.out" 2>&1
check "and it sees the file system and starts its programs" test ! -s "$work/diff.out"
[ -s "$work/diff.out" ] && sed 's/^/        /' "$work/diff.out" | head -30

echo "== a program too big for a branch to reach the added code (#112)"
# Antigravity's code is 330 MB: the code the hook adds is at the end of it, and the call it takes
# over is at its beginning, further than a branch reaches (128 MB). A stand-in with the same
# Syscall6, 150 MB of code after it and no note (tests/go/far).
if aarch64-linux-gnu-gcc -nostdlib -static -Wl,-T,"$here/tests/go/far/far.ld" -Wl,-z,max-page-size=65536 -o "$work/far" "$here/tests/go/far/far.S" 2>/dev/null; then
  far_out() { (cd "$root/home/user" && env -i CORTEX_ROOT="$root" PATH=/usr/bin:/bin HOME=/home/user timeout 120 "$1" 2>&1); }
  far_sees_rootfs() { far_out "$work/far" | grep -q 'Fake Ubuntu 26.04'; }
  far_sees_rootfs_of() { far_out "$work/$1" | grep -q 'Fake Ubuntu 26.04'; }
  far_misses_rootfs() { ! far_sees_rootfs; }
  cp "$work/far" "$work/far-plain"
  check "unpatched, it does not see the file system (the control)" far_misses_rootfs
  before=$(hash_of "$work/far")
  "$work/gopatch" "$root" "$work/far" >/dev/null
  check "the hook patches it" test "$(hash_of "$work/far")" != "$before"
  check "the call is an indirect jump now, which is the only way to reach the code" bash -c "aarch64-linux-gnu-objdump -d '$work/far' 2>/dev/null | grep -B3 -E 'cmn\s+x0, #0xfff' | grep -q -E 'br\s+x16'"
  check "it sees the file system" far_sees_rootfs
  once=$(hash_of "$work/far")
  "$work/gopatch" "$root" "$work/far" >/dev/null
  check "a second patch changes nothing" test "$(hash_of "$work/far")" = "$once"
  CORTEX_NO_GOSYS=1 "$work/gopatch" "$root" "$work/far" >/dev/null
  check "CORTEX_NO_GOSYS takes the code out again, exactly" test "$(hash_of "$work/far")" = "$before"
  "$work/gopatch-old" "$root" "$work/far" >/dev/null
  check "a newer Cortex replaces the code of an older one in it" test "$(hash_of "$work/far")" != "$before"
  "$work/gopatch" "$root" "$work/far" >/dev/null
  check "and the result is exactly the one of a first patch" test "$(hash_of "$work/far")" = "$once"
  # Antigravity has both: the code is out of a branch's reach, and other data starts the padding after it (#118)
  pad_with_data "$work/far-plain" "$work/far-meta" 5000 >/dev/null
  before=$(hash_of "$work/far-meta")
  "$work/gopatch" "$root" "$work/far-meta" >/dev/null
  check "with other data at the start of the padding it is patched" test "$(hash_of "$work/far-meta")" != "$before"
  check "the call is an indirect jump" bash -c "aarch64-linux-gnu-objdump -d '$work/far-meta' 2>/dev/null | grep -B3 -E 'cmn\s+x0, #0xfff' | grep -q -E 'br\s+x16'"
  check "and it sees the file system" far_sees_rootfs_of far-meta
  CORTEX_NO_GOSYS=1 "$work/gopatch" "$root" "$work/far-meta" >/dev/null
  check "CORTEX_NO_GOSYS takes the code out again, exactly" test "$(hash_of "$work/far-meta")" = "$before"
  rm -f "$work/far" "$work/far-plain" "$work/far-meta"
else
  echo "  skip  the program too big for a branch (it did not build)"
fi

echo "== other data at the start of the padding between two segments (#118)"
# Antigravity has its .comment, .shstrtab and section headers (4 KB) right after a segment and 14 KB
# of zeros after them, which the code needs 9 KB of: the zeros are used, the other data stays where it is
# (and becomes a part of the segment, which is made to reach the code). Here the largest padding of the
# test program starts with that much that is not zero (with zeros among it, as headers have).
for junk in 4300 15000; do
  where=$(pad_with_data "$work/gotest" "$work/meta" "$junk")
  read -r gap_start gap_junk gap_len <<<"$where"
  echo "  (the padding of $gap_len bytes starts with $gap_junk of other data)"
  cp "$work/meta" "$work/meta-before"
  before=$(hash_of "$work/meta")
  "$work/gopatch" "$root" "$work/meta" >/dev/null
  check "$junk bytes of other data: the hook patches it" test "$(hash_of "$work/meta")" != "$before"
  check "the other data is as it was" cmp -s -n "$gap_junk" -i "$gap_start:$gap_start" "$work/meta" "$work/meta-before"
  check "the file keeps its size" size_is_right "$work/meta" "$(stat -c %s "$work/meta-before")"
  run_in_root "$work/meta" | same_as_expected > "$work/diff.out" 2>&1
  check "and it sees the file system and starts its programs" test ! -s "$work/diff.out"
  [ -s "$work/diff.out" ] && sed 's/^/        /' "$work/diff.out" | head -30
  once=$(hash_of "$work/meta")
  "$work/gopatch" "$root" "$work/meta" >/dev/null
  check "a second patch changes nothing" test "$(hash_of "$work/meta")" = "$once"
  CORTEX_NO_GOSYS=1 "$work/gopatch" "$root" "$work/meta" >/dev/null
  check "CORTEX_NO_GOSYS takes the code out again, exactly" test "$(hash_of "$work/meta")" = "$before"
  "$work/gopatch-old" "$root" "$work/meta" >/dev/null
  "$work/gopatch" "$root" "$work/meta" >/dev/null
  check "a newer Cortex replaces the code of an older one in it, to the same result" test "$(hash_of "$work/meta")" = "$once"
done
rm -f "$work/meta" "$work/meta-before"

echo "== a program without a padding that holds the code"
# How long the paddings are depends on the size of the code before them, so a program may have none of 9 KB:
# one of fifty, and the test program itself with one release of Go. The code goes to the end of the file.
no_room() { # what it is, the program, how it is started: "" (by the emulator) or hook (by bash with the hook)
  local before size once
  fill_paddings "$2" "$work/full" 4000
  cp "$work/full" "$work/full2"
  before=$(hash_of "$work/full")
  size=$(stat -c %s "$work/full")
  "$work/gopatch" "$root" "$work/full" >/dev/null
  check "$1: the code is a segment of its own at the end of the file" test "$(code_is_in "$work/full")" = end
  check "$1: the rest of the file is as it was, but for the headers and the call" \
    test "$(cmp -l -n "$size" "$work/full" "$work/full2" | wc -l)" -le 76
  once=$(hash_of "$work/full")
  "$work/gopatch" "$root" "$work/full" >/dev/null
  check "$1: a second patch changes nothing" test "$(hash_of "$work/full")" = "$once"
  if [ "$3" = hook ]; then
    cp "$work/full2" "$root/usr/bin/gotest-full"
    via_hook "/usr/bin/gotest-full" | same_as_expected > "$work/diff.out" 2>&1
    check "$1: the hook put it there too" test "$(code_is_in "$root/usr/bin/gotest-full")" = end
  else
    run_in_root "$work/full" | same_as_expected > "$work/diff.out" 2>&1
  fi
  check "$1: it sees the file system and starts its programs" test ! -s "$work/diff.out"
  [ -s "$work/diff.out" ] && sed 's/^/        /' "$work/diff.out" | head -30
  CORTEX_NO_GOSYS=1 "$work/gopatch" "$root" "$work/full" >/dev/null
  check "$1: CORTEX_NO_GOSYS takes the code out again, exactly" test "$(hash_of "$work/full")" = "$before"
  # For another rootfs the code is replaced, and the file does not grow each time
  mkdir -p "$work/rootfs3"
  "$work/gopatch" "$root" "$work/full" >/dev/null
  "$work/gopatch" "$work/rootfs3" "$work/full" >/dev/null
  check "$1: for another rootfs it is replaced" test "$(hash_of "$work/full")" != "$once"
  "$work/gopatch" "$root" "$work/full" >/dev/null
  check "$1: and back, to the same file" test "$(hash_of "$work/full")" = "$once"
  # Data that something added behind it stays when the code is taken out
  printf 'more data' >> "$work/full"
  CORTEX_NO_GOSYS=1 "$work/gopatch" "$root" "$work/full" >/dev/null
  check "$1: data added behind the code stays" test "$(code_is_in "$work/full") $(tail -c 9 "$work/full")" = "none more data"
  rm -f "$work/full" "$work/full2" "$root/usr/bin/gotest-full"
}
no_room "a static program" "$work/gotest" ""
[ -e "$work/gotest-android" ] && no_room "a program for Android" "$work/gotest-android" hook
# With cgo the system's linker makes the file and glibc's ld.so loads it (#101)
if (cd "$here/tests/go/gotest" && CC=aarch64-linux-gnu-gcc GOTOOLCHAIN= GOFLAGS=-mod=mod CGO_ENABLED=1 GOOS=linux GOARCH=arm64 \
    go build -trimpath -ldflags "-s -w -linkmode=external" -o "$work/gotest-cgo" .) 2>"$work/cgo-build.err" &&
   readelf -lW "$work/gotest-cgo" | grep -q 'interpreter: /lib/ld-linux'; then
  no_room "a program with cgo" "$work/gotest-cgo" hook
else
  echo "  skip  a program with cgo (it did not build: $(head -1 "$work/cgo-build.err"))"
fi

echo "== a newer Cortex replaces the code of an older one"
cp "$work/gotest" "$work/upgraded"
"$work/gopatch-old" "$root" "$work/upgraded" >/dev/null
older=$(hash_of "$work/upgraded")
if [ "$(code_is_in "$work/upgraded")" = none ]; then
  echo "  skip  a program patched with the older code works (it found no room in this one)"
else
  run_in_root "$work/upgraded" | same_as_expected > "$work/diff.out" 2>&1
  check "a program patched with the older code works" test ! -s "$work/diff.out"
fi
"$work/gopatch" "$root" "$work/upgraded" >/dev/null
check "the newer patcher changed it" test "$(hash_of "$work/upgraded")" != "$older"
fresh=$(hash_of "$work/patched")
check "and the result is exactly the one of a first patch" test "$(hash_of "$work/upgraded")" = "$fresh"
run_in_root "$work/upgraded" | same_as_expected > "$work/diff.out" 2>&1
check "and it works" test ! -s "$work/diff.out"

echo "== another root file system"
root2=$work/rootfs2
cp -a "$root" "$root2"
echo 'PRETTY_NAME="Other root"' > "$root2/etc/os-release"
cp "$work/patched" "$work/moved"
"$work/gopatch" "$root2" "$work/moved" >/dev/null
(cd "$root2/home/user" && env -i CORTEX_ROOT="$root2" PATH=/usr/bin:/bin HOME=/home/user timeout 300 "$work/moved" 2>&1) | grep -q '^os-release=PRETTY_NAME="Other root"'
check "a program moved to another rootfs is patched for it" test "${PIPESTATUS[1]}" = 0

echo "== root mode: a chroot of the rootfs, where the rootfs's own path does not exist"
cp "$work/patched" "$work/inchroot"
mv "$root" "$root.away"
mkdir -p "$work/emptyhome"
(cd "$work/emptyhome" && env -i CORTEX_ROOT="$root" PATH=/usr/bin:/bin HOME=/tmp timeout 120 "$work/inchroot" 2>&1) > "$work/chroot.out"
mv "$root.away" "$root"
check "the program does not map paths there (it sees the host's own)" bash -c "grep -q '^os-release=' '$work/chroot.out' && ! grep -q 'Fake Ubuntu' '$work/chroot.out' && grep -q '^stat-missing=true' '$work/chroot.out'"

echo "== a C program's system() and popen() (#49)"
# glibc's system() and popen() start /bin/sh from inside the C library, where the hook's execve() does
# not see it: the kernel started the machine's /bin/sh (Android's), which then failed to link against
# Ubuntu's libraries ("CANNOT LINK EXECUTABLE sh: libc.so has bad ELF magic"). Here the machine's sh
# is the host's: the command ran there and saw the host's files instead of the rootfs's.
cat > "$work/shell.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
int main(void) {
    int st = system("read l < /etc/os-release; echo \"system: $l\"; exit 3");
    printf("system status: %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    fflush(stdout);
    FILE *r = popen("read l < /etc/os-release; echo \"$l\"", "r");
    char line[256] = "";
    if (r && fgets(line, sizeof(line), r)) line[strcspn(line, "\n")] = 0;
    int rs = r ? pclose(r) : -1;
    printf("popen r: %s status %d\n", line, rs);
    FILE *w = popen("read x; [ \"$x\" = hi ] && exit 0 || exit 5", "w");
    if (w) fputs("hi\n", w);
    int ws = w ? pclose(w) : -1;
    printf("popen w status: %d\n", WIFEXITED(ws) ? WEXITSTATUS(ws) : -1);
    printf("system(NULL): %d\n", system(NULL));
    return 0;
}
EOF
aarch64-linux-gnu-gcc -O2 -o "$root/usr/bin/shelltest" "$work/shell.c"
expected_shell='system: PRETTY_NAME="Fake Ubuntu 26.04"
system status: 3
popen r: PRETTY_NAME="Fake Ubuntu 26.04" status 0
popen w status: 0
system(NULL): 1'
shell_out=$(via_hook "/usr/bin/shelltest")
check "system() and popen() run Ubuntu's shell, which sees the rootfs" test "$shell_out" = "$expected_shell"
[ "$shell_out" = "$expected_shell" ] || printf '%s\n' "$shell_out" | sed 's/^/        /'

echo "== what is left alone"
before=$(hash_of "$root/usr/bin/hello")
"$work/gopatch" "$root" "$root/usr/bin/hello" >/dev/null
check "a dynamic C program is not changed" test "$(hash_of "$root/usr/bin/hello")" = "$before"
printf 'int main(void){return 0;}\n' > "$work/static.c"
aarch64-linux-gnu-gcc -static -O2 -o "$work/static" "$work/static.c" 2>/dev/null
cp "$work/static" "$work/static.before"
"$work/gopatch" "$root" "$work/static" >/dev/null
check "a static C program gets no Go code" bash -c "! grep -q CXGOSYS1 '$work/static'"

echo "== Go versions"
for v in ${CORTEX_GO_TEST_VERSIONS:-}; do
  if build_go "$work/gotest-$v" "$v" -ldflags "-s -w" 2>/dev/null; then
    "$work/gopatch" "$root" "$work/gotest-$v" >/dev/null
    run_in_root "$work/gotest-$v" | same_as_expected > "$work/diff.out" 2>&1
    check "Go $v" test ! -s "$work/diff.out"
  else
    echo "  skip  Go $v (toolchain not available)"
  fi
done

echo
echo "$passed passed, $failed failed"
[ "$failed" = 0 ]
