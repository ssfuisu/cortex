#!/bin/bash
# libcortex-run.so, which starts programs of a rootfs for other apps (docs/embedding.md, #124), built for
# the C library of this machine's cross compiler and run with qemu-user on a small rootfs of its files:
# what it does to the rootfs, the environment it makes, and how it starts programs.
#
#     tests/scripts/test_runtime_package.sh
#
# Needs aarch64-linux-gnu-gcc and qemu-aarch64, and the kernel has to know qemu for AArch64 programs
# (binfmt_misc), as the launcher starts the runner. Without them the test says so and passes, unless
# CORTEX_REQUIRE_QEMU_TESTS=1. The 32-bit part runs when arm-linux-gnueabihf-gcc and qemu-arm are there.
set -u
umask 022
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
skip() {
  echo "skip: $1"
  [ "${CORTEX_REQUIRE_QEMU_TESTS:-0}" = 1 ] && exit 1
  exit 0
}
work=$(mktemp -d "${TMPDIR:-/tmp}/cortex-runtime.XXXXXX")
[ -n "${KEEP_WORK:-}" ] && echo "work: $work" || trap 'rm -rf "$work"' EXIT
passed=0 failed=0
is() { # name, what is expected, what came
  if [ "$2" = "$3" ]; then
    passed=$((passed + 1)); echo "  ok    $1"
  else
    failed=$((failed + 1)); echo "  FAIL  $1"; echo "        expected: $2"; echo "        got:      $3"
  fi
}

echo "== the Java class"
# PtyNative of the package declares the functions of the app's own PtyNative, in the same order, with as
# many arguments
kt=$(tr -d '\n' < "$here/app/src/main/java/org/cortex/terminal/pty/PtyNative.kt" | grep -o 'external fun [^)]*)' |
  sed 's/external fun //; s/(\(.*\))/(\1,/; s/[^(,]*:[^,]*,/,/g; s/ //g')
java=$(tr -d '\n' < "$here/runtime/java/org/cortex/terminal/pty/PtyNative.java" | grep -o 'static native [^)]*)' |
  sed 's/static native [^ ]* //; s/(\(.*\))/(\1,/; s/[^(,]*,/,/g; s/ //g')
is "it has the functions of the library" "$kt" "$java"

for tool in aarch64-linux-gnu-gcc qemu-aarch64; do
  command -v "$tool" >/dev/null 2>&1 || skip "$tool is not installed"
done
cpp=$here/app/src/main/cpp

oneline() { tr '\n' ' ' | sed 's/ $//'; }

try() { # name of the architecture, its compiler, its triplet, its ld.so, options for the runner
  local arch=$1 cc=$2 triplet=$3 ldso=$4 cross=/usr/$3/lib
  local lib=$work/$arch/lib root=$work/$arch/files/rootfs
  shift 4
  echo "== $arch"
  mkdir -p "$lib" "$root"/{usr/bin,usr/lib/"$triplet",usr/share/doc,etc/alternatives,root,tmp,var/lib,home/u}
  ln -s usr/bin "$root/bin"; ln -s usr/lib "$root/lib"
  for f in "$ldso" libc.so.6 libm.so.6 libgcc_s.so.1; do cp -L "$cross/$f" "$root/usr/lib/$triplet/"; done
  ln -s "$triplet/$ldso" "$root/lib/$ldso"
  "$cc" -std=gnu11 -O2 -static -Wall -Wextra -Werror -Wno-format-truncation -DCORTEX_VERSION='"1.2.3"' -o "$lib/libcortex-run.so" "$cpp/cortex-run.c" || exit 1
  "$cc" -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -fvisibility=hidden -O2 -fPIC -shared -w \
    -nostdlib -Wl,-e,_start -Wl,-Bsymbolic -Wl,--no-undefined -Wl,-z,max-page-size=16384 "$@" -o "$lib/libcortex-exec.so" "$cpp/cortex-exec.c" || exit 1
  "$cc" -std=gnu11 -shared -fPIC -O1 -w -Wl,-Bsymbolic-functions -o "$lib/libcortex-hook.so" "$cpp/cortex-hook.c" -ldl || exit 1
  "$cc" -std=gnu11 -O2 -w -o "$root/usr/bin/show" -x c - <<'EOC' || exit 1
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv) {
    char dir[PATH_MAX];
    if (argc > 2 && strcmp(argv[1], "env") == 0) {
        for (int i = 2; i < argc; i++) printf("%s=%s\n", argv[i], getenv(argv[i]) ? getenv(argv[i]) : "(unset)");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "state") == 0) {
        struct sigaction pipe_action;
        sigset_t blocked;
        sigaction(SIGPIPE, NULL, &pipe_action);
        sigprocmask(SIG_BLOCK, NULL, &blocked);
        printf("umask %03o, SIGPIPE %s, SIGTERM %s\n", umask(0), pipe_action.sa_handler == SIG_IGN ? "ignored" : "default",
               sigismember(&blocked, SIGTERM) ? "blocked" : "open");
        return 0;
    }
    for (int i = 0; i < argc; i++) printf("[%s]", argv[i]);
    printf(" in %s, uid %d gid %d\n", getcwd(dir, sizeof(dir)), (int)getuid(), (int)getgid());
    return 41;
}
EOC
  # a shell that only shows how it was started
  "$cc" -O2 -w -o "$root/usr/bin/sh" -x c - <<'EOC' || exit 1
#include <stdio.h>
int main(int argc, char **argv) { for (int i = 0; i < argc; i++) printf("<%s>", argv[i]); puts(""); return 0; }
EOC
  # with the signals and the umask that an app has
  "$cc" -O2 -w -static -o "$work/$arch/as_app" -x c - <<'EOC' || exit 1
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv) {
    sigset_t all;
    sigfillset(&all);
    signal(SIGPIPE, SIG_IGN);
    umask(077);
    sigprocmask(SIG_BLOCK, &all, NULL);
    execv(argv[1], argv + 1);
    return 99;
}
EOC
  printf 'root:x:0:0:root:/root:/bin/sh\nu:x:1000:1000:U:/home/u:/bin/show\n' > "$root/etc/passwd"
  "$lib/libcortex-run.so" --version > "$work/out" 2>&1 || { echo "skip: the kernel cannot start $arch programs here (no qemu in binfmt_misc)"; [ "$arch" = arm64 ] && skip "nothing more to test"; return; }
  is "--version" "cortex-run 1.2.3" "$(cat "$work/out")"

  # Links: a distribution's absolute ones become relative, Android's stay
  ln -s /etc/alternatives/tool "$root/usr/bin/tool"
  ln -s /usr/bin/show "$root/etc/alternatives/tool"
  ln -s /sdcard "$root/home/u/sdcard"
  ln -s /proc/self/mounts "$root/etc/mtab"
  mkdir -p "$work/$arch/want"
  for f in "$ldso" libc.so.6; do
    python3 -I - "$here/scripts/patch-bootstrap-ld.py" "$root/usr/lib/$triplet/$f" "$work/$arch/want/$f" <<'EOP' >/dev/null
import runpy, sys
data, count = runpy.run_path(sys.argv[1])["patch_elf_bytes"](bytearray(open(sys.argv[2], "rb").read()), sys.argv[2])
assert count > 0
open(sys.argv[3], "wb").write(data)
EOP
  done
  local before; before=$(stat -c %Y "$root/usr/lib/$triplet/libc.so.6")
  "$lib/libcortex-run.so" --rootfs "$root" --prepare; is "--prepare succeeds" 0 $?
  is "absolute links into the rootfs are made relative" "../../etc/alternatives/tool ../../usr/bin/show" "$(readlink "$root/usr/bin/tool") $(readlink "$root/etc/alternatives/tool")"
  is "links to Android's files stay" "/sdcard /proc/self/mounts" "$(readlink "$root/home/u/sdcard") $(readlink "$root/etc/mtab")"
  for f in "$ldso" libc.so.6; do
    is "$f is patched as the app's own bootstrap is" same "$(cmp -s "$work/$arch/want/$f" "$root/usr/lib/$triplet/$f" && echo same || echo different)"
  done
  is "its time stays" "$before" "$(stat -c %Y "$root/usr/lib/$triplet/libc.so.6")"
  is "the hook is in the rootfs" same "$(cmp -s "$lib/libcortex-hook.so" "$root/usr/lib/libcortex-hook.so" && echo same)"
  is "no files are left behind" "" "$(find "$root" -name '*.cortex-*')"
  echo old > "$root/usr/lib/libcortex-hook.so"
  local inode; inode=$(stat -c %i "$root/usr/lib/$triplet/libc.so.6")

  run() { env -i PATH=/system/bin LD_PRELOAD=/none.so CLASSPATH=/x.jar CORTEX_X=1 KEPT=yes "$work/$arch/as_app" "$lib/libcortex-run.so" --rootfs "$root/" "$@" 2>&1; }
  is "a program, its arguments, directory, user and exit code" "[/bin/show][a b][*] in /root, uid 0 gid 0 41" "$({ run -- /bin/show 'a b' '*'; echo $?; } | oneline)"
  is "another version of the hook was replaced" same "$(cmp -s "$lib/libcortex-hook.so" "$root/usr/lib/libcortex-hook.so" && echo same)"
  is "a patched library is not written again" "$inode" "$(stat -c %i "$root/usr/lib/$triplet/libc.so.6")"
  is "a program behind links" "[/bin/tool] in /usr/share/doc, uid 0 gid 0" "$(run --cwd=/usr/share/doc /bin/tool)"
  is "--user" "[/bin/show] in /home/u, uid 1000 gid 1000" "$(run -u 1000:1000,27,4 /bin/show)"
  is "signals and umask are not the app's" "umask 022, SIGPIPE default, SIGTERM open" "$(run /bin/show state)"
  is "the environment" "HOME=$root/home/u
USER=u
SHELL=/bin/show
TMPDIR=$root/tmp
CORTEX_ROOT=$root
CORTEX_EXEC_RUNNER=$lib/libcortex-exec.so
CORTEX_IDS=1000,1000,1000:7,7,7:27,4
LD_PRELOAD=$root/usr/lib/libcortex-hook.so
TERM=xterm-256color
KEPT=yes
CLASSPATH=(unset)
CORTEX_X=(unset)
A=b c
LANG=tr_TR.UTF-8" "$(run --user=1000:7,27,4 -e 'A=b c' -eLANG=tr_TR.UTF-8 /bin/show env HOME USER SHELL TMPDIR CORTEX_ROOT CORTEX_EXEC_RUNNER CORTEX_IDS LD_PRELOAD TERM KEPT CLASSPATH CORTEX_X A LANG)"
  is "a name is left to the shell, which looks it up" '<sh><-c><exec "$0" "$@"><show><x y>' "$(run show 'x y')"
  printf '#!/bin/sh\n' > "$root/usr/bin/script"; chmod 755 "$root/usr/bin/script"
  is "a script is left to the shell" '<sh><-c><exec "$0" "$@"></bin/script>' "$(run /bin/script)"
  is "without a program, the user's login shell" "[/bin/show][-l] in /home/u, uid 1000 gid 1000" "$(run --user 1000:1000)"

  is "no rootfs" "cortex-run: no --rootfs (see --help) 125" "$({ "$lib/libcortex-run.so" sh 2>&1; echo $?; } | oneline)"
  is "Android's own root is refused" "cortex-run: --rootfs /: that is Android's own system 125" "$({ "$lib/libcortex-run.so" -r / sh 2>&1; echo $?; } | oneline)"
  is "an empty rootfs" "cortex-run: no $ldso in $work/$arch/want: it has to be a glibc system for this architecture 125" "$({ "$lib/libcortex-run.so" -r "$work/$arch/want" sh 2>&1; echo $?; } | oneline)"
  is "a wrong user" "cortex-run: --user u: expected UID[:GID[,GROUP...]] 125" "$({ "$lib/libcortex-run.so" -r "$root" -u u sh 2>&1; echo $?; } | oneline)"
  is "an option without its value" "cortex-run: --rootfs needs a value (see --help) 125" "$({ "$lib/libcortex-run.so" --rootfs 2>&1; echo $?; } | oneline)"
  is "an unknown option" "cortex-run: unknown option --bind (see --help) 125" "$({ "$lib/libcortex-run.so" -r "$root" --bind x 2>&1; echo $?; } | oneline)"
}
try arm64 aarch64-linux-gnu-gcc aarch64-linux-gnu ld-linux-aarch64.so.1 -mgeneral-regs-only
if command -v arm-linux-gnueabihf-gcc >/dev/null 2>&1 && command -v qemu-arm >/dev/null 2>&1 && [ -e /usr/arm-linux-gnueabihf/lib/libc.so.6 ]; then
  try armhf arm-linux-gnueabihf-gcc arm-linux-gnueabihf ld-linux-armhf.so.3
fi
echo "$passed passed, $failed failed"
[ "$failed" -eq 0 ]
