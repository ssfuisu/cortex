#!/bin/bash
# Small C programs run under qemu-user with the AArch64 hook loaded, for what a mistake in the hook
# did to real programs before: each check is the call that crashed or failed in one of them.
#
#     tests/scripts/test_hook_qemu.sh
#
# Needs aarch64-linux-gnu-gcc (with its libraries in /usr/aarch64-linux-gnu) and qemu-aarch64. Without
# them the test says so and passes, unless CORTEX_REQUIRE_QEMU_TESTS=1.
set -u
umask 022 # the modes the tests expect are those of the usual umask
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
skip() {
  echo "skip: $1"
  [ "${CORTEX_REQUIRE_QEMU_TESTS:-0}" = 1 ] && exit 1
  exit 0
}
for tool in aarch64-linux-gnu-gcc qemu-aarch64; do
  command -v "$tool" >/dev/null 2>&1 || skip "$tool is not installed"
done
cross=/usr/aarch64-linux-gnu/lib
[ -e "$cross/ld-linux-aarch64.so.1" ] || skip "the AArch64 C library is not in $cross"

work=$(mktemp -d "${TMPDIR:-/tmp}/cortex-hook-qemu.XXXXXX")
[ -n "${KEEP_WORK:-}" ] && echo "work: $work" || trap 'rm -rf "$work"' EXIT
passed=0
failed=0
ok() { passed=$((passed + 1)); echo "  ok    $1"; }
bad() { failed=$((failed + 1)); echo "  FAIL  $1"; }
check() { # name, then a command that succeeds when the check does
  local name=$1
  shift
  if "$@"; then ok "$name"; else bad "$name"; fi
}

echo "== building"
# Without -fno-delete-null-pointer-checks: the hook is meant to be right without that flag too
[ -e "$here/app/src/main/cpp/gosys/gosys_blob.h" ] || "$here/scripts/build-gosys.sh" >/dev/null 2>&1
aarch64-linux-gnu-gcc -std=gnu11 -shared -fPIC -O3 -w -Wl,-z,max-page-size=16384 -Wl,-Bsymbolic-functions -o "$work/hook.so" \
  "$here/app/src/main/cpp/cortex-hook.c" -ldl || { echo "the hook did not build"; exit 1; }
mkdir -p "$work/root/tmp" "$work/root/etc" "$work/root/lib/aarch64-linux-gnu"
# The C library inside the rootfs too, for the programs that start others (the hook maps absolute paths into it)
for f in ld-linux-aarch64.so.1 libc.so.6 libm.so.6 libgcc_s.so.1; do cp -L "$cross/$f" "$work/root/lib/aarch64-linux-gnu/" 2>/dev/null; done

# Runs a program with the hook preloaded, as ld.so does for Ubuntu's programs in Cortex
run() {
  (cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
    --preload "$work/hook.so" --library-path "$cross" "$@" 2>&1 | grep -v "cannot be preloaded")
}
prog() { # name, source on stdin
  aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -o "$work/$1" -x c - || { echo "$1 did not build"; exit 1; }
}

echo "== programs"
# Rust's standard library asks whether statx exists by calling it with a NULL path and a NULL buffer
# (EFAULT: it does). glibc's header marks both nonnull, so the compiler removed the hook's NULL
# check and every Rust program (ripgrep, rustc, cargo...) crashed at its first file access.
prog statx_probe <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
int main(void) {
    errno = 0;
    int r = statx(0, NULL, 0, STATX_ALL, NULL);
    printf("statx(NULL, NULL) = %d, %s\n", r, errno == EFAULT ? "EFAULT" : errno == ENOSYS ? "ENOSYS" : "other");
    return 0;
}
EOC
out=$(run "$work/statx_probe")
check "statx with a NULL path and buffer answers EFAULT, as Rust's probe expects" test "$out" = "statx(NULL, NULL) = -1, EFAULT"
[ "$out" = "statx(NULL, NULL) = -1, EFAULT" ] || echo "        got: $out"

# Ubuntu does not use SELinux: libselinux found Android's and pam_rootok then refused root, so chfn
# and `adduser --gecos` (the installation of PostgreSQL) failed
prog selinux <<'EOC'
#include <stdio.h>
extern int is_selinux_enabled(void) __attribute__((weak));
int main(void) {
    printf("is_selinux_enabled=%d\n", is_selinux_enabled ? is_selinux_enabled() : -1);
    return 0;
}
EOC
out=$(run "$work/selinux")
check "SELinux is off for Ubuntu's programs" test "$out" = "is_selinux_enabled=0"
[ "$out" = "is_selinux_enabled=0" ] || echo "        got: $out"

# The shadow database comes from the rootfs: libc reads the machine's own /etc/shadow, which Android
# does not have, and pam_unix's account check for root failed with "Authentication failure"
printf 'cortexuser:$6$salt$hash:19000:1:99999:7:::\ncortexlock:!:19001::::::\n' > "$work/root/etc/shadow"
prog shadow <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <shadow.h>
#include <stdio.h>
int main(void) {
    struct spwd *e = getspnam("cortexuser");
    if (e) printf("getspnam: %s %s last=%ld min=%ld max=%ld warn=%ld inact=%ld\n", e->sp_namp, e->sp_pwdp, e->sp_lstchg, e->sp_min, e->sp_max, e->sp_warn, e->sp_inact);
    else printf("getspnam: none (%d)\n", errno);
    struct spwd buf, *res = NULL;
    char raw[512];
    int rc = getspnam_r("cortexlock", &buf, raw, sizeof(raw), &res);
    printf("getspnam_r: rc=%d %s %s last=%ld min=%ld\n", rc, res ? res->sp_namp : "none", res ? res->sp_pwdp : "-", res ? res->sp_lstchg : 0, res ? res->sp_min : 0);
    printf("unknown: %s\n", getspnam("nosuchuser-cortex") ? "found" : "none");
    return 0;
}
EOC
out=$(run "$work/shadow")
expected_shadow=$'getspnam: cortexuser $6$salt$hash last=19000 min=1 max=99999 warn=7 inact=-1\ngetspnam_r: rc=0 cortexlock ! last=19001 min=-1\nunknown: none'
check "getspnam reads the shadow file of the rootfs" test "$out" = "$expected_shadow"
[ "$out" = "$expected_shadow" ] || printf '        got:\n%s\n' "$out"

# The ARM translator's memory files (ndk_translation keeps one at descriptor 3) survive close(),
# closefrom() and close_range(): the hook finds them at its start. Here a program of the test makes a
# memory file named like the translator's, puts it at descriptor 3 and starts the next one.
prog kept_child <<'EOC'
#define _GNU_SOURCE
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
int main(int argc, char **argv) {
    if (argc > 1) {
        int extra = atoi(argv[1]);
        printf("posix_spawn 3=%s extra=%s\n",
               fcntl(3, F_GETFD) >= 0 ? "kept" : "gone",
               fcntl(extra, F_GETFD) < 0 ? "closed" : "open");
        return 0;
    }
    close(3);
    syscall(SYS_close_range, 3u, ~0u, 0);
    printf("descriptor 3 after close(): %s\n", fcntl(3, F_GETFD) >= 0 ? "kept" : "gone");
    fflush(stdout);
    int extra = open("/dev/null", O_RDONLY);
    if (extra <= 3) return 2;
    char extra_str[16];
    snprintf(extra_str, sizeof(extra_str), "%d", extra);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addclose(&fa, 3);
    posix_spawn_file_actions_addclosefrom_np(&fa, 3);
    pid_t pid = 0;
    char *args[] = { "kept_child", extra_str, NULL };
    int rc = posix_spawn(&pid, "/bin/kept_child", &fa, NULL, args, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(extra);
    if (rc != 0) return 3;
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 4;
}
EOC
prog kept_parent <<'EOC'
#define _GNU_SOURCE
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
int main(int argc, char **argv) {
    // This program started without a translator's file (the memory file is made below), so the hook
    // would tell the next one that there is none; as on a machine that has a translator, it is not
    putenv("CORTEX_NT=1");
    int fd = memfd_create("child", 0);
    if (fd != 3) {
        if (dup2(fd, 3) != 3) return 2;
        close(fd);
    }
    char *args[] = { argv[1], "--preload", argv[2], "--library-path", argv[3], argv[4], NULL };
    execv(argv[1], args);
    return 3;
}
EOC
mkdir -p "$work/root/bin" && cp "$work/kept_child" "$work/root/bin/kept_child"
out=$(run "$work/kept_parent" "$work/root/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1" "$work/hook.so" "$work/root/lib/aarch64-linux-gnu" "$work/kept_child")
want="descriptor 3 after close(): kept
posix_spawn 3=kept extra=closed"
check "a descriptor that is the translator's memory file stays open" test "$out" = "$want"
[ "$out" = "$want" ] || echo "        got: $out"

# A program that found no translator's files tells the ones it starts, which then do not look (the
# look is a system call to /proc/self/fd in every program that is started)
prog nt_child <<'EOC'
#include <stdio.h>
#include <stdlib.h>
int main(void) {
    const char *v = getenv("CORTEX_NT");
    printf("CORTEX_NT=%s\n", v ? v : "unset");
    return 0;
}
EOC
prog nt_parent <<'EOC'
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) {
    if (argc > 1) putenv(argv[1]);
    char *args[] = { "nt_child", NULL };
    execv("/bin/nt_child", args);
    return 3;
}
EOC
mkdir -p "$work/root/bin" && cp "$work/nt_child" "$work/root/bin/nt_child"
out=$(run "$work/nt_parent")
check "a program started by one that found no translator is told so" test "$out" = "CORTEX_NT=0"
[ "$out" = "CORTEX_NT=0" ] || echo "        got: $out"
out=$(run "$work/nt_parent" CORTEX_NT=1)
check "a value of its own is left as it is" test "$out" = "CORTEX_NT=1"
[ "$out" = "CORTEX_NT=1" ] || echo "        got: $out"

# Under targetSdk >= 29 (W^X), CORTEX_EXEC_RUNNER (libcortex-exec.so) must be used directly for
# valid rootfs ELFs in both execve() and posix_spawn(), must survive env -i, and must NOT mask
# ENOENT for nonexistent files. Build mock_runner for the host so binfmt_misc (when registered
# without the preserve-argv0 'P' flag) never overwrites argv[0].
if command -v gcc >/dev/null 2>&1; then
  gcc -std=gnu11 -O2 -w -o "$work/mock_runner" -x c -
else
  aarch64-linux-gnu-gcc -std=gnu11 -static -O2 -w -o "$work/mock_runner" -x c -
fi <<'EOC' || { echo "mock_runner did not build"; exit 1; }
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {
    const char *env = getenv("CORTEX_EXEC_RUNNER");
    int is_ld = (argc > 0 && argv[0] && strstr(argv[0], "ld-linux") != NULL);
    printf("runner=%s ld=%d\n", (env && env[0]) ? "set" : "unset", is_ld);
    return 0;
}
EOC
prog runner_check <<'EOC'
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
int main(void) {
    char *empty[] = { NULL };
    char *miss[] = { "/bin/no_such_binary", NULL };
    errno = 0;
    int r = execve("/bin/no_such_binary", miss, empty);
    printf("missing=%d errno=%d\n", r, errno == ENOENT ? 1 : 0);
    fflush(stdout);
    pid_t pid = 0;
    char *args[] = { "nt_child", NULL };
    int rc = posix_spawn(&pid, "/bin/nt_child", NULL, NULL, args, empty);
    if (rc != 0) { printf("spawn_err=%d\n", rc); return 1; }
    int st = 0;
    waitpid(pid, &st, 0);
    fflush(stdout);
    execve("/bin/nt_child", args, empty);
    return 2;
}
EOC
out=$( (cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" CORTEX_EXEC_RUNNER="$work/mock_runner" \
  timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" --preload "$work/hook.so" --library-path "$cross" "$work/runner_check" 2>&1 | grep -v "cannot be preloaded") )
want="missing=-1 errno=1
runner=set ld=1
runner=set ld=1"
check "CORTEX_EXEC_RUNNER is used directly by posix_spawn and execve, preserved across env -i, and does not mask ENOENT" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# The descriptors of an ordinary program are closed as asked
prog plain_child <<'EOC'
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int main(void) {
    int fd = open("/dev/null", O_RDONLY);
    close(fd);
    printf("descriptor %d after close(): %s\n", fd, fcntl(fd, F_GETFD) >= 0 ? "open" : "closed");
    return 0;
}
EOC
out=$(run "$work/plain_child")
check "other descriptors are closed as asked" bash -c "[[ '$out' == *'after close(): closed' ]]"

# dpkg makes each new directory with mode 0 and sets its mode a moment later. The hook hides a failing
# chmod (the app owns few of the files it is asked to change), so when that one failed the directory
# stayed at 0 and nothing could be put in it: "Permission denied" in /usr/share/applications and the
# other directories an installation made (#44). The app is root for the program, and root can enter
# every directory, so a new directory always keeps its owner's rights.
prog mkdir_zero <<'EOC'
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
int main(int argc, char **argv) {
    struct stat st;
    char inside[256];
    if (mkdir(argv[1], 0) != 0) { perror("mkdir"); return 1; }
    stat(argv[1], &st);
    printf("mkdir %o", st.st_mode & 07777);
    if (mkdirat(AT_FDCWD, argv[2], 0) != 0) { perror("mkdirat"); return 1; }
    stat(argv[2], &st);
    printf(" mkdirat %o", st.st_mode & 07777);
    if (mkdir(argv[3], 0555) != 0) { perror("mkdir"); return 1; }
    stat(argv[3], &st);
    printf(" readonly %o", st.st_mode & 07777);
    snprintf(inside, sizeof(inside), "%s/inside", argv[1]);
    int fd = open(inside, O_CREAT | O_WRONLY, 0644);
    printf(" inside %s\n", fd >= 0 ? "made" : "denied");
    return 0;
}
EOC
mkdir -p "$work/mkdir-test"
out=$(cd "$work/mkdir-test" && run "$work/mkdir_zero" zero-dir zero-at ro-dir)
check "a directory made with mode 0 keeps its owner's rights, a read-only one stays readable and enterable" \
  test "$out" = "mkdir 700 mkdirat 700 readonly 755 inside made"
[ "$out" = "mkdir 700 mkdirat 700 readonly 755 inside made" ] || echo "        got: $out"

# Directories that an earlier version left at mode 0 (dpkg makes a directory with mode 0 and sets the
# mode after; see above), or that a package made read-only, refuse every name, though the app is root
# for the program and root would not be refused. When a call that makes or removes a name is refused in
# a directory of the app's own that has lost its owner's rights, the rights are given back and the call
# made once more (#44). Run as another user than root (root is never refused by the kernel).
# (as root, or with passwordless sudo, as on the runners of GitHub: becoming another user needs one of them)
priv=""
[ "$(id -u)" = 0 ] || { sudo -n true >/dev/null 2>&1 && priv="sudo -n"; }
if { [ "$(id -u)" = 0 ] || [ -n "$priv" ]; } && command -v setpriv >/dev/null 2>&1 && id nobody >/dev/null 2>&1; then
  prog repair <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv) {
    char p[512];
    snprintf(p, sizeof(p), "%s/file", argv[1]);
    int fd = open(p, O_CREAT | O_WRONLY, 0644);
    printf("open %s;", fd >= 0 ? "ok" : strerror(errno));
    if (fd >= 0) close(fd);
    snprintf(p, sizeof(p), "%s/sub", argv[2]);
    printf(" mkdir %s;", mkdir(p, 0755) == 0 ? "ok" : strerror(errno));
    snprintf(p, sizeof(p), "%s/link", argv[3]);
    printf(" symlink %s;", symlink("target", p) == 0 ? "ok" : strerror(errno));
    snprintf(p, sizeof(p), "%s/moved", argv[4]);
    printf(" rename %s;", rename(argv[5], p) == 0 ? "ok" : strerror(errno));
    snprintf(p, sizeof(p), "%s/f", argv[6]);
    printf(" unlink %s;", unlink(p) == 0 ? "ok" : strerror(errno));
    snprintf(p, sizeof(p), "%s/sub", argv[7]);
    printf(" rmdir %s\n", rmdir(p) == 0 ? "ok" : strerror(errno));
    return 0;
}
EOC
  chmod 755 "$work"
  chmod -R a+rX "$work/root" "$work/hook.so" "$work/repair" 2>/dev/null
  # In the rootfs's /tmp (the program names them /tmp/nb/..., as Ubuntu's programs do)
  nb="$work/root/tmp/nb"
  $priv install -d -o nobody -g nogroup -m 755 "$nb"
  as_nobody() { $priv setpriv --reuid=65534 --regid=65534 --clear-groups "$@"; }
  for d in d1 d2 d3 d4; do as_nobody mkdir -m 000 "$nb/$d"; done
  as_nobody touch "$nb/src4"
  as_nobody mkdir "$nb/d5" && as_nobody touch "$nb/d5/f" && as_nobody chmod 000 "$nb/d5"
  as_nobody mkdir "$nb/d6" && as_nobody mkdir "$nb/d6/sub" && as_nobody chmod 000 "$nb/d6"
  out=$(cd "$nb" && as_nobody env -i CORTEX_ROOT="$work/root" HOME=/tmp timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
    --preload "$work/hook.so" --library-path "$cross" "$work/repair" /tmp/nb/d1 /tmp/nb/d2 /tmp/nb/d3 /tmp/nb/d4 /tmp/nb/src4 /tmp/nb/d5 /tmp/nb/d6 2>&1 | grep -v "cannot be preloaded")
  expected="open ok; mkdir ok; symlink ok; rename ok; unlink ok; rmdir ok"
  check "a directory without its owner's rights is given them when a name is refused in it" test "$out" = "$expected"
  [ "$out" = "$expected" ] || echo "        got: $out"
  modes=$(for d in d1 d2 d3 d4 d5 d6; do stat -c %a "$nb/$d"; done | tr '\n' ' ')
  check "and it keeps no other change than the owner's rights (modes: $modes)" test "$modes" = "700 700 700 700 700 700 "
  # setcap (snapd's installation, and others'): the kernel gives an app no capabilities, so root of
  # Cortex has them recorded. Here too the kernel has to refuse them: as nobody
  prog caps <<'EOC'
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/xattr.h>
#include <unistd.h>
#define CAPS "security.capability"
static const char one[20] = "\1\0\0\2one", two[20] = "\1\0\0\2two";
static const char *e(long r) { return r >= 0 ? "ok" : errno == EPERM ? "EPERM" : errno == ENODATA ? "ENODATA" : errno == EEXIST ? "EEXIST" : "other"; }
int main(int argc, char **argv) {
    const char *f = argv[1];
    char v[64] = "";
    if (setxattr(f, "user.probe", "x", 1, 0)) { puts("no user attributes"); return 0; }
    int fd = open(f, O_RDWR);
    printf("get %s\n", e(getxattr(f, CAPS, v, sizeof(v))));
    errno = 0;
    int r = setxattr(f, CAPS, one, sizeof(one), 0);
    printf("set %s errno %d\n", e(r), r ? 0 : errno);
    if (r) return 0;
    printf("get %ld %s\n", (long)getxattr(f, CAPS, v, sizeof(v)), v + 4);
    printf("size %ld\n", (long)lgetxattr(f, CAPS, NULL, 0));
    printf("create %s\n", e(lsetxattr(f, CAPS, two, sizeof(two), XATTR_CREATE)));
    errno = 0;
    r = fsetxattr(fd, CAPS, two, sizeof(two), 0);
    printf("fset %s errno %d\n", e(r), errno);
    printf("fget %ld %s\n", (long)fgetxattr(fd, CAPS, v, sizeof(v)), v + 4);
    printf("other name %s\n", e(setxattr(f, "security.other", "x", 1, 0)));
    printf("remove %s\n", e(removexattr(f, CAPS)));
    printf("get %s\n", e(getxattr(f, CAPS, v, sizeof(v))));
    printf("remove again %s\n", e(lremovexattr(f, CAPS)));
    printf("fremove %s\n", e(fremovexattr(fd, CAPS)));
    return 0;
}
EOC
  as_nobody touch "$nb/tool"
  caps_() { (cd "$nb" && as_nobody env -i CORTEX_ROOT="$work/root" HOME=/tmp CORTEX_IDS="$1" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
    --preload "$work/hook.so" --library-path "$cross" "$work/caps" "$nb/tool" 2>&1 | grep -v "cannot be preloaded"); }
  out=$(caps_ "0,0,0:0,0,0:0")
  want="get ENODATA
set ok errno 0
get 20 one
size 20
create EEXIST
fset ok errno 0
fget 20 two
other name EPERM
remove ok
get ENODATA
remove again ENODATA
fremove ENODATA"
  if [ "$out" = "no user attributes" ]; then
    echo "  skip  recorded file capabilities ($nb is on a file system without user attributes)"
  else
    check "root of Cortex sets, reads and removes file capabilities, which are recorded (setcap)" test "$out" = "$want"
    [ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
    out=$(caps_ "1000,1000,1000:1000,1000,1000:1000,27")
    check "a user of Cortex who is not root gets the kernel's refusal" test "$out" = "get ENODATA
set EPERM errno 0"
    [ "$out" = "get ENODATA
set EPERM errno 0" ] || echo "$out" | sed 's/^/        /'
  fi
  $priv rm -rf "$nb" # owned by nobody: the cleanup at the end could not remove it
elif [ "${CORTEX_REQUIRE_QEMU_TESTS:-0}" = 1 ]; then
  bad "the repair of directories needs root or passwordless sudo, setpriv and the user nobody (required by CORTEX_REQUIRE_QEMU_TESTS=1)"
else
  echo "  skip  the repair of directories (needs root or passwordless sudo, setpriv and the user nobody)"
fi

# The app connects to each server the hook reports, to see whether it serves web pages. Gradle's
# daemon and other programs that talk to each other over TCP let the kernel pick their port and
# accept one connection, which the app's took: they read EOF (#51). Only a port the program chose,
# below the kernel's own range, is reported.
prog listeners <<'EOC'
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
static int serve(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&sin, sizeof(sin)) != 0 || listen(fd, 4) != 0) return -1;
    socklen_t len = sizeof(sin);
    getsockname(fd, (struct sockaddr *)&sin, &len);
    return ntohs(sin.sin_port);
}
int main(int argc, char **argv) {
    int picked = serve(0);
    // A port of its own below the kernel's range: the first one that is free
    int chosen = -1;
    for (int p = atoi(argv[1]); chosen < 0 && p < atoi(argv[1]) + 200; p++) chosen = serve(p);
    int unbound = socket(AF_INET, SOCK_STREAM, 0);
    listen(unbound, 4); // the kernel binds it to a port of its own
    struct sockaddr_in sin;
    socklen_t len = sizeof(sin);
    getsockname(unbound, (struct sockaddr *)&sin, &len);
    printf("%d %d %d\n", picked, chosen, ntohs(sin.sin_port));
    return 0;
}
EOC
mkdir -p "$work/root/run/cortex/listening"
# Candidates must sit below the range the kernel picks ports from (what the hook reads, 32768 if unknown)
ephemeral_low=$(awk '{print $1}' /proc/sys/net/ipv4/ip_local_port_range 2>/dev/null)
case "$ephemeral_low" in ''|*[!0-9]*) ephemeral_low=32768 ;; esac
[ "$ephemeral_low" -gt 1424 ] || ephemeral_low=32768
chosen_port=$((1024 + $$ % (ephemeral_low - 1224)))
read -r picked chosen unbound <<<"$(run "$work/listeners" "$chosen_port")"
reported=$(ls "$work/root/run/cortex/listening" | sort -n | tr '\n' ' ')
check "a server on a port it chose is reported to the app" test "$chosen" -gt 0 -a -e "$work/root/run/cortex/listening/$chosen"
check "servers on ports the kernel picked are not (reported: $reported)" test "$reported" = "$chosen "
[ "$reported" = "$chosen " ] || echo "        ports: picked $picked, chosen $chosen, unbound $unbound"

# A program that finds its libraries through its RUNPATH (Ubuntu's adb: /usr/lib/<arch>/android)
# or its RPATH. ld.so opens those directories itself, without the hook, so they have to reach it
# mapped into the rootfs; before, adb stopped with "libbase.so.0: cannot open shared object file".
for kind in runpath rpath; do
  case $kind in
    runpath) libdir=/usr/lib/aarch64-linux-gnu/android; dtags=--enable-new-dtags ;;
    rpath) libdir=/usr/lib/private-$kind; dtags=--disable-new-dtags ;;
  esac
  mkdir -p "$work/root$libdir" "$work/root/usr/bin"
  echo 'int priv_answer(void) { return 42; }' | aarch64-linux-gnu-gcc -shared -fPIC -w -Wl,-soname,libpriv_$kind.so.0 \
    -o "$work/root$libdir/libpriv_$kind.so.0" -x c - || { echo "libpriv_$kind did not build"; exit 1; }
  printf '#include <stdio.h>\nint priv_answer(void);\nint main(void) { printf("answer %%d\\n", priv_answer()); return 0; }\n' |
    aarch64-linux-gnu-gcc -O2 -w -o "$work/root/usr/bin/use_$kind" -x c - -x none "$work/root$libdir/libpriv_$kind.so.0" \
      -Wl,$dtags,-rpath,$libdir || { echo "use_$kind did not build"; exit 1; }
done
prog start_private <<'EOC'
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
int main(int argc, char **argv) {
    char *args[] = { argv[1], NULL };
    if (argc > 2) { // posix_spawn(), as Python's subprocess and many others start programs
        pid_t pid;
        if (posix_spawn(&pid, argv[1], NULL, NULL, args, environ) != 0) return 4;
        int status = 0;
        waitpid(pid, &status, 0);
        return WIFEXITED(status) ? WEXITSTATUS(status) : 5;
    }
    execv(argv[1], args);
    perror("execv");
    return 3;
}
EOC
for kind in runpath rpath; do
  out=$(run "$work/start_private" /usr/bin/use_$kind)
  check "a program finds its libraries through its ${kind^^} (execve)" test "$out" = "answer 42"
  [ "$out" = "answer 42" ] || echo "        got: $out"
done
out=$(run "$work/start_private" /usr/bin/use_runpath spawn)
check "a program finds its libraries through its RUNPATH (posix_spawn)" test "$out" = "answer 42"
[ "$out" = "answer 42" ] || echo "        got: $out"

# A library found only through /etc/ld.so.conf.d (ld.so's cache on Linux, which ld.so cannot use here)
mkdir -p "$work/root/opt/conflib" "$work/root/etc/ld.so.conf.d"
echo 'int conf_answer(void) { return 7; }' | aarch64-linux-gnu-gcc -shared -fPIC -w -Wl,-soname,libconf.so.0 \
  -o "$work/root/opt/conflib/libconf.so.0" -x c - || { echo "libconf did not build"; exit 1; }
printf '#include <stdio.h>\nint conf_answer(void);\nint main(void) { printf("conf %%d\\n", conf_answer()); return 0; }\n' |
  aarch64-linux-gnu-gcc -O2 -w -o "$work/root/usr/bin/use_conf" -x c - -x none "$work/root/opt/conflib/libconf.so.0" ||
  { echo "use_conf did not build"; exit 1; }
out=$(run "$work/start_private" /usr/bin/use_conf)
check "a library outside the usual directories is not found without ld.so.conf" test "$out" != "conf 7"
echo 'include /etc/ld.so.conf.d/*.conf' >"$work/root/etc/ld.so.conf"
echo '/opt/conflib  # added by hand' >"$work/root/etc/ld.so.conf.d/zz-conflib.conf"
out=$(run "$work/start_private" /usr/bin/use_conf)
check "it is found once its directory is in /etc/ld.so.conf.d" test "$out" = "conf 7"
[ "$out" = "conf 7" ] || echo "        got: $out"

# ldd runs ld.so itself on the program: it gets the same --library-path
prog ldlist <<'EOC'
#include <stdio.h>
#include <unistd.h>
int main(int argc, char **argv) {
    char *args[] = { "ld-linux-aarch64.so.1", "--list", argv[1], NULL };
    execv("/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1", args);
    perror("execv");
    return 3;
}
EOC
out=$(run "$work/ldlist" /usr/bin/use_runpath)
check "ld.so --list (ldd) finds a library through the program's RUNPATH" sh -c 'echo "$1" | grep -q "libpriv_runpath.so.0 => .*/android/libpriv_runpath.so.0" && ! echo "$1" | grep -q "not found"' sh "$out"
echo "$out" | grep -q "not found" && echo "        got: $out"
out=$(run "$work/ldlist" /usr/bin/use_conf)
check "and one through ld.so.conf" sh -c 'echo "$1" | grep -q "libconf.so.0 => .*/opt/conflib/libconf.so.0"' sh "$out"

# A --library-path of the caller's own stays as it is, and the program is still found in the rootfs
prog ldlist_own <<'EOC'
#include <stdio.h>
#include <unistd.h>
int main(int argc, char **argv) {
    char *args[] = { "ld-linux-aarch64.so.1", "--library-path", "/nonexistent", "--list", argv[1], NULL };
    execv("/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1", args);
    perror("execv");
    return 3;
}
EOC
out=$(run "$work/ldlist_own" /usr/bin/use_runpath)
check "ld.so --library-path DIR PROGRAM opens the program in the rootfs" sh -c 'echo "$1" | grep -q "libpriv_runpath.so.0"' sh "$out"
echo "$out" | grep -q "libpriv_runpath.so.0" || echo "        got: $out"

# ldconfig does nothing, but marks ld.so.cache changed: an edit of a .conf file counts after it, also in
# a process that read the configuration before
prog run_ldconfig <<'EOC'
#include <stdio.h>
#include <unistd.h>
int main(void) {
    char *args[] = { "ldconfig", NULL };
    execv("/sbin/ldconfig", args);
    perror("execv");
    return 3;
}
EOC
rm -f "$work/root/etc/ld.so.cache"
run "$work/run_ldconfig" >/dev/null
check "ldconfig marks /etc/ld.so.cache changed" test -e "$work/root/etc/ld.so.cache"

# The RUNPATH of a library the program needs (fio: librbd.so.1 names /usr/lib/<arch>/ceph, where its
# libceph-common.so.2 is). The exec does not read the libraries: their RUNPATH directories are in a
# file of /etc/ld.so.conf.d, written when it is missing and when ldconfig runs.
rp_conf="$work/root/etc/ld.so.conf.d/zz-cortex-runpath.conf"
mkdir -p "$work/root/usr/lib/aarch64-linux-gnu/ceph" "$work/root/usr/lib/aarch64-linux-gnu/origin/sub"
build_chain() { # name, the directory of the inner library, the RUNPATH the outer one names it by
  echo "int $1_inner(void) { return 5; }" | aarch64-linux-gnu-gcc -shared -fPIC -w -Wl,-soname,lib$1inner.so.2 \
    -o "$2/lib$1inner.so.2" -x c - || { echo "lib$1inner did not build"; exit 1; }
  printf 'int %s_inner(void);\nint %s_outer(void) { return %s_inner() + 1; }\n' "$1" "$1" "$1" |
    aarch64-linux-gnu-gcc -shared -fPIC -w -Wl,-soname,lib$1outer.so.1 -o "$work/root/usr/lib/aarch64-linux-gnu/lib$1outer.so.1" \
      -x c - -x none "$2/lib$1inner.so.2" "-Wl,--enable-new-dtags,-rpath,$3" || { echo "lib$1outer did not build"; exit 1; }
  printf '#include <stdio.h>\nint %s_outer(void);\nint main(void) { printf("%s %%d\\n", %s_outer()); return 0; }\n' "$1" "$1" "$1" |
    aarch64-linux-gnu-gcc -O2 -w -o "$work/root/usr/bin/use_$1" -x c - -x none "$work/root/usr/lib/aarch64-linux-gnu/lib$1outer.so.1" \
      -Wl,--allow-shlib-undefined || { echo "use_$1 did not build"; exit 1; }
}
build_chain rbd "$work/root/usr/lib/aarch64-linux-gnu/ceph" /usr/lib/aarch64-linux-gnu/ceph
rm -f "$rp_conf"
out=$(run "$work/start_private" /usr/bin/use_rbd)
check "a program finds what one of its libraries has in that library's RUNPATH" test "$out" = "rbd 6"
[ "$out" = "rbd 6" ] || echo "        got: $out"
check "the directory is listed in /etc/ld.so.conf.d, and only what is not searched already" \
  sh -c 'grep -qx "/usr/lib/aarch64-linux-gnu/ceph" "$1" && ! grep -q "android\|conflib" "$1"' sh "$rp_conf"
# one installed later counts after ldconfig, as on Linux
build_chain late "$work/root/usr/lib/aarch64-linux-gnu/origin/sub" /usr/lib/aarch64-linux-gnu/origin/sub
before=$(run "$work/start_private" /usr/bin/use_late)
run "$work/run_ldconfig" >/dev/null
out=$(run "$work/start_private" /usr/bin/use_late)
check "ldconfig reads the libraries again: one installed since is found after it" \
  sh -c '[ "$1" != "late 6" ] && [ "$2" = "late 6" ] && grep -qx "/usr/lib/aarch64-linux-gnu/origin/sub" "$3" && grep -qx "/usr/lib/aarch64-linux-gnu/ceph" "$3"' \
  sh "$before" "$out" "$rp_conf"
[ "$out" = "late 6" ] || echo "        got: $out (before ldconfig: $before)"

# System V shared memory (X's MIT-SHM): Android's seccomp filter blocks it, the hook keeps the segments
# in files. One process makes a segment, another one (started anew, so nothing is inherited) attaches it.
mkdir -p "$work/root/usr/lib" && cp "$work/hook.so" "$work/root/usr/lib/libcortex-hook.so" # children get the hook too
prog shm_peer <<'EOC'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
int main(int argc, char **argv) {
    int id = argc > 2 ? shmget((key_t)strtol(argv[2], NULL, 16), 0, 0) : atoi(argv[1]);
    if (id < 0) { perror("shmget"); return 2; }
    char *p = shmat(id, NULL, 0);
    if (p == (void *)-1) { perror("shmat"); return 3; }
    printf("peer read: %s\n", p);
    strcpy(p + 512, "pong");
    shmdt(p);
    return 0;
}
EOC
cp "$work/shm_peer" "$work/root/usr/bin/shm_peer"
prog shm_main <<'EOC'
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/wait.h>
static int run_peer(char *a1, char *a2) {
    pid_t pid = fork();
    if (pid == 0) {
        char *args[] = { "shm_peer", a1, a2, NULL };
        execv("/usr/bin/shm_peer", args);
        _exit(127);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
int main(void) {
    int id = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
    if (id < 0) { perror("shmget"); return 2; }
    char *p = shmat(id, NULL, 0);
    if (p == (void *)-1) { perror("shmat"); return 3; }
    strcpy(p, "ping");
    char seg[64];
    snprintf(seg, sizeof(seg), "/tmp/.cortex-sysv-shm/seg-%d", id);
    printf("backed by %s\n", access(seg, F_OK) == 0 ? "a file" : "the kernel");
    char ids[32];
    snprintf(ids, sizeof(ids), "%d", id);
    int rc = run_peer(ids, NULL);
    printf("peer exit %d, wrote back: %s\n", rc, p + 512);
    struct shmid_ds ds;
    int stat_rc = shmctl(id, IPC_STAT, &ds);
    printf("stat %d size %zu\n", stat_rc, stat_rc == 0 ? (size_t)ds.shm_segsz : (size_t)0);
    printf("rmid %d\n", shmctl(id, IPC_RMID, NULL));
    printf("still mapped: %s\n", p);
    /* GTK and cairo mark a segment removed right after asking X to attach it: it still attaches */
    char *again = shmat(id, NULL, 0);
    printf("attach after rmid: %s\n", again == (void *)-1 ? "refused" : again);
    if (again != (void *)-1) shmdt(again);
    struct shmid_ds rds;
    printf("removed mode: %s\n", shmctl(id, IPC_STAT, &rds) == 0 && (rds.shm_perm.mode & 01000) ? "SHM_DEST" : "live");
    shmdt(p);
    /* a key: the peer finds the segment by it */
    int kid = shmget(0x5ca1ab1e, 8192, IPC_CREAT | 0600);
    char *k = shmat(kid, NULL, 0);
    strcpy(k, "by key");
    printf("same key again: %s\n", shmget(0x5ca1ab1e, 0, 0) == kid ? "same id" : "other id");
    printf("exclusive: %s\n", shmget(0x5ca1ab1e, 8192, IPC_CREAT | IPC_EXCL | 0600) < 0 ? "refused" : "allowed");
    rc = run_peer("0", "5ca1ab1e");
    printf("key peer exit %d, wrote back: %s\n", rc, k + 512);
    struct shmid_ds kds;
    memset(&kds, 0, sizeof(kds));
    kds.shm_perm.mode = 0400;
    int set_rc = shmctl(kid, IPC_SET, &kds);
    int kstat = shmctl(kid, IPC_STAT, &kds);
    printf("ipc_set %d mode %o, null %s\n", set_rc, kstat == 0 ? kds.shm_perm.mode & 0777u : 0u,
           shmctl(kid, IPC_SET, NULL) < 0 ? "refused" : "allowed");
    shmctl(kid, IPC_RMID, NULL);
    printf("key after rmid: %s\n", shmget(0x5ca1ab1e, 0, 0) < 0 ? "gone" : "still there");
    /* once their time is over, the next segment made deletes the removed ones' files */
    setenv("CORTEX_SHM_RMID_GRACE", "0", 1);
    int last = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
    shmctl(last, IPC_RMID, NULL);
    return 0;
}
EOC
out=$(run "$work/shm_main")
check "the segment is the hook's (a file), not the kernel's" sh -c 'echo "$1" | grep -q "backed by a file"' sh "$out"
check "a segment is shared with another process" sh -c 'echo "$1" | grep -q "peer read: ping" && echo "$1" | grep -q "peer exit 0, wrote back: pong"' sh "$out"
check "IPC_STAT tells its size" sh -c 'echo "$1" | grep -q "stat 0 size 4096"' sh "$out"
check "IPC_RMID keeps the mapping and still lets it be attached (X's MIT-SHM)" sh -c 'echo "$1" | grep -q "rmid 0" && echo "$1" | grep -q "still mapped: ping" && echo "$1" | grep -q "attach after rmid: ping" && echo "$1" | grep -q "removed mode: SHM_DEST"' sh "$out"
check "a key finds its segment, IPC_EXCL is refused" sh -c 'echo "$1" | grep -q "same key again: same id" && echo "$1" | grep -q "exclusive: refused" && echo "$1" | grep -q "key peer exit 0, wrote back: pong" && echo "$1" | grep -q "key after rmid: gone"' sh "$out"
echo "$out" | grep -q "key after rmid: gone" || echo "$out" | sed 's/^/        /'
check "IPC_SET keeps the new rights (read-only), a NULL buffer is refused" sh -c 'echo "$1" | grep -q "ipc_set 0 mode 444, null refused"' sh "$out"
check "the removed segments leave no files" sh -c '[ -z "$(ls -A "$1" 2>/dev/null)" ]' sh "$work/root/tmp/.cortex-sysv-shm"

# A library loaded with dlopen() that finds its own dependencies through its RUNPATH (PulseAudio's
# modules, many plugins): ld.so looked for them outside the rootfs
mkdir -p "$work/root/usr/lib/aarch64-linux-gnu/plugdeps" "$work/root/usr/lib/plugins"
echo 'int dep_value(void) { return 99; }' | aarch64-linux-gnu-gcc -shared -fPIC -w -Wl,-soname,libplugdep.so.1 \
  -o "$work/root/usr/lib/aarch64-linux-gnu/plugdeps/libplugdep.so.1" -x c - || { echo "libplugdep did not build"; exit 1; }
printf 'int dep_value(void);\nint plugin_value(void) { return dep_value() + 1; }\n' |
  aarch64-linux-gnu-gcc -shared -fPIC -w -o "$work/root/usr/lib/plugins/plugin.so" -x c - -x none \
    "$work/root/usr/lib/aarch64-linux-gnu/plugdeps/libplugdep.so.1" \
    -Wl,--enable-new-dtags,-rpath,/usr/lib/aarch64-linux-gnu/plugdeps || { echo "plugin did not build"; exit 1; }
prog load_plugin <<'EOC'
#include <dlfcn.h>
#include <stdio.h>
int main(void) {
    void *h = dlopen("/usr/lib/plugins/plugin.so", RTLD_NOW);
    if (!h) { printf("dlopen failed: %s\n", dlerror()); return 1; }
    int (*f)(void) = (int (*)(void))dlsym(h, "plugin_value");
    printf("plugin %d\n", f ? f() : -1);
    return 0;
}
EOC
out=$(run "$work/load_plugin")
check "dlopen() of a library whose dependency is in its RUNPATH" test "$out" = "plugin 100"
[ "$out" = "plugin 100" ] || echo "        got: $out"

# The RUNPATH of a dependency: a plugin without one needs a library that ld.so finds, which needs
# another in its own RUNPATH (XFCE's PulseAudio plugin: libpulse.so.0, then libpulsecommon). And a
# library asked for by its name alone (dlopen("libpulse.so.0"), as Firefox and SDL do).
mkdir -p "$work/root/usr/lib/aarch64-linux-gnu/deepdeps" "$work/root/usr/lib/mid"
echo 'int deep_value(void) { return 40; }' | aarch64-linux-gnu-gcc -shared -fPIC -w -Wl,-soname,libdeep.so.1 \
  -o "$work/root/usr/lib/aarch64-linux-gnu/deepdeps/libdeep.so.1" -x c - || { echo "libdeep did not build"; exit 1; }
printf 'int deep_value(void);\nint mid_value(void) { return deep_value() + 1; }\n' |
  aarch64-linux-gnu-gcc -shared -fPIC -w -Wl,-soname,libmid.so.1 -o "$work/root/usr/lib/mid/libmid.so.1" -x c - -x none \
    "$work/root/usr/lib/aarch64-linux-gnu/deepdeps/libdeep.so.1" \
    -Wl,--enable-new-dtags,-rpath,/usr/lib/aarch64-linux-gnu/deepdeps || { echo "libmid did not build"; exit 1; }
printf 'int mid_value(void);\nint plugin_value(void) { return mid_value() + 1; }\n' |
  aarch64-linux-gnu-gcc -shared -fPIC -w -o "$work/root/usr/lib/plugins/plugin2.so" -x c - -x none \
    "$work/root/usr/lib/mid/libmid.so.1" || { echo "plugin2 did not build"; exit 1; }
prog load_plugin2 <<'EOC'
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) {
        const char *e = dlerror();
        printf("dlopen failed: %s\n", e && strstr(e, "cannot open shared object file") ? "cannot open shared object file" : (e ? e : "no message"));
        return 1;
    }
    int (*f)(void) = (int (*)(void))dlsym(h, argv[2]);
    printf("%s %d\n", argv[2], f ? f() : -1);
    return 0;
}
EOC
run_mid() { # the directory to start in, then the library and the function
  local dir=$1
  shift
  (cd "$dir" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
    --preload "$work/hook.so" --library-path "$cross:$work/root/usr/lib/mid" "$work/load_plugin2" "$@" 2>&1 | grep -v "cannot be preloaded")
}
out="$(run_mid "$work" /usr/lib/plugins/plugin2.so plugin_value); $(run_mid "$work" libmid.so.1 mid_value)"
out="$out; $(run_mid "$work/root/usr/lib" ./plugins/plugin2.so plugin_value); $(run_mid "$work" libnothere.so.9 x)"
want="plugin_value 42; mid_value 41; plugin_value 42; dlopen failed: cannot open shared object file"
check "dlopen() finds what a dependency has in its own RUNPATH: by path, by name, by a relative path" test "$out" = "$want"
[ "$out" = "$want" ] || echo "        got: $out"

# Credentials over a Unix socket (SCM_CREDENTIALS) go out as the process's real ones: getuid() is
# root's 0 here, and the kernel refuses ids that are not the sender's (PulseAudio's clients failed).
# What comes in (SCM_CREDENTIALS, SO_PEERCRED) is shown as the ids a program sees for itself: a
# server that compares its peer with getuid() refused its own user (dbus-daemon, so XFCE's settings)
prog send_creds <<'EOC'
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/syscall.h>
int main(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return 2;
    int on = 1;
    setsockopt(sv[1], SOL_SOCKET, SO_PASSCRED, &on, sizeof(on));
    struct ucred peer = { 0, 12345, 12345 };
    socklen_t peer_len = sizeof(peer);
    if (getsockopt(sv[0], SOL_SOCKET, SO_PEERCRED, &peer, &peer_len) == 0)
        printf("peer ids %u %u, mine %u %u\n", (unsigned)peer.uid, (unsigned)peer.gid, (unsigned)getuid(), (unsigned)getgid());
    struct ucred cred = { getpid(), getuid(), getgid() };
    char ctrl[CMSG_SPACE(sizeof(cred))];
    char byte = 'x';
    struct iovec iov = { &byte, 1 };
    struct msghdr msg = { 0 };
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof(ctrl);
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_CREDENTIALS;
    c->cmsg_len = CMSG_LEN(sizeof(cred));
    memcpy(CMSG_DATA(c), &cred, sizeof(cred));
    ssize_t n = sendmsg(sv[0], &msg, 0);
    printf("sendmsg %s\n", n == 1 ? "sent" : "refused");
    char rctrl[CMSG_SPACE(sizeof(cred))];
    struct msghdr rmsg = { 0 };
    char rbyte;
    struct iovec riov = { &rbyte, 1 };
    rmsg.msg_iov = &riov;
    rmsg.msg_iovlen = 1;
    rmsg.msg_control = rctrl;
    rmsg.msg_controllen = sizeof(rctrl);
    if (recvmsg(sv[1], &rmsg, 0) == 1) {
        struct cmsghdr *rc = CMSG_FIRSTHDR(&rmsg);
        struct ucred got;
        if (rc && rc->cmsg_type == SCM_CREDENTIALS) {
            memcpy(&got, CMSG_DATA(rc), sizeof(got));
            printf("received pid %s\n", got.pid == getpid() ? "mine" : "other");
            printf("received ids %u %u\n", (unsigned)got.uid, (unsigned)got.gid);
        }
    }
    return 0;
}
EOC
out=$(run "$work/send_creds")
# The kernel takes only the sender's real ids (this shell's: the hook emulates root only inside), so
# a message that went out had them; as root they are 0 as well and the rewrite cannot be told apart,
# CI runs the tests as a user
check "SCM_CREDENTIALS are sent with the real ids" sh -c 'echo "$1" | grep -q "sendmsg sent" && echo "$1" | grep -q "received pid mine"' sh "$out"
check "the peer of a Unix socket has the ids the program sees for itself" sh -c 'echo "$1" | grep -q "peer ids 0 0, mine 0 0" && echo "$1" | grep -q "received ids 0 0"' sh "$out"
echo "$out" | grep -q "received ids 0 0" || echo "$out" | sed 's/^/        /'

# lstat() of a link reports the length of the target readlink() gives (rewritten); the hook keeps that
# length instead of reading the link at every lstat(), and a link replaced by another is read again
mkdir -p "$work/root/etc/alternatives"
rm -f "$work/root/etc/alternatives/lnk-test"
ln -s "$work/root/usr/bin/lnk-target" "$work/root/etc/alternatives/lnk-test"
prog link_sizes <<'EOC'
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv) {
    const char *p = "/etc/alternatives/lnk-test";
    char buf[4096];
    struct stat a, b, c;
    for (int i = 0; i < 3; i++) lstat(p, &a);
    fstatat(AT_FDCWD, p, &b, AT_SYMLINK_NOFOLLOW);
    ssize_t r = readlink(p, buf, sizeof(buf));
    printf("first: lstat %lld fstatat %lld readlink %zd\n", (long long)a.st_size, (long long)b.st_size, r);
    // replaced by a link to another place, as update-alternatives does
    char real[4096];
    snprintf(real, sizeof(real), "%s%s", argv[1], p);
    if (unlink(real) != 0 || symlink("/usr/lib/a/much/longer/target/name", real) != 0) return 2;
    lstat(p, &c);
    r = readlink(p, buf, sizeof(buf));
    printf("replaced: lstat %lld readlink %zd\n", (long long)c.st_size, r);
    // a buffer too small for the target as the kernel stores it (with the rootfs path in front) but
    // large enough for the rewritten one: the whole of it, as coreutils' readlink asks (64 bytes)
    snprintf(real, sizeof(real), "%s/usr/share/doc/a-name-that-makes-the-real-target-long", argv[1]);
    unlink(real);
    if (symlink(real, "/tmp/long-link") != 0 && symlink(real, "/tmp/long-link") != 0) return 3;
    char small[64];
    r = readlink("/tmp/long-link", small, sizeof(small));
    printf("small buffer: %zd %.*s\n", r, (int)(r > 0 ? r : 0), small);
    r = readlinkat(AT_FDCWD, "/tmp/long-link", small, 20);
    printf("smaller than the target: %zd %.*s\n", r, (int)(r > 0 ? r : 0), small);
    errno = 0;
    r = readlink("/tmp/long-link", small, 0);
    int err = errno;
    printf("no buffer: %zd %s\n", r, err == EINVAL ? "EINVAL" : "other");
    return 0;
}
EOC
mkdir -p "$work/root/tmp"
rm -f "$work/root/tmp/long-link"
out=$(run "$work/link_sizes" "$work/root")
want="first: lstat 19 fstatat 19 readlink 19
replaced: lstat 34 readlink 34
small buffer: 53 /usr/share/doc/a-name-that-makes-the-real-target-long
smaller than the target: 20 /usr/share/doc/a-nam
no buffer: -1 EINVAL"
check "lstat() and readlink() report the rewritten target: again after the link is replaced, whole in a small buffer" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# A link of /proc points elsewhere while it stays the same inode (dup2() gives fd/N another file): its
# size is never kept. Its raw size is 64, which the hook reads only with a rootfs path shorter than
# that, as on a phone: the root is given by a short name here.
prog fd_link_size <<'EOC'
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
int main(void) {
    char fdlink[64], buf[4096];
    int one = open("/etc/alternatives", O_RDONLY | O_DIRECTORY);
    int two = open("/usr/share/doc", O_RDONLY | O_DIRECTORY);
    if (one < 0 || two < 0) return 2;
    snprintf(fdlink, sizeof(fdlink), "/proc/self/fd/%d", one);
    struct stat st;
    lstat(fdlink, &st);
    lstat(fdlink, &st);
    dup2(two, one);
    lstat(fdlink, &st);
    ssize_t r = readlink(fdlink, buf, sizeof(buf));
    printf("after dup2: lstat %s readlink\n", (ssize_t)st.st_size == r ? "agrees with" : "differs from");
    return 0;
}
EOC
mkdir -p "$work/root/usr/share/doc"
short_root="/tmp/cxr$$"
ln -sfn "$work/root" "$short_root"
out=$( (cd "$work" && env -i CORTEX_ROOT="$short_root" HOME="$work" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
  --preload "$work/hook.so" --library-path "$cross" "$work/fd_link_size" 2>&1 | grep -v "cannot be preloaded") )
rm -f "$short_root"
check "lstat() of a /proc fd link follows dup2() (its size is not kept)" test "$out" = "after dup2: lstat agrees with readlink"
[ "$out" = "after dup2: lstat agrees with readlink" ] || echo "        got: $out"

# A library loaded with RTLD_DEEPBIND (every PHP extension) looks for libc's functions in libc
# before the hook: its calls were not seen, so it opened Android's files instead of Ubuntu's
echo marker > "$work/root/etc/deepbind-marker"
printf '#include <unistd.h>\nint plugin_sees(void) { return access("/etc/deepbind-marker", F_OK) == 0; }\n' |
  aarch64-linux-gnu-gcc -shared -fPIC -w -o "$work/root/usr/lib/plugins/deepbind.so" -x c - || { echo "deepbind.so did not build"; exit 1; }
prog load_deepbind <<'EOC'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
int main(void) {
    void *h = dlopen("/usr/lib/plugins/deepbind.so", RTLD_NOW | RTLD_DEEPBIND);
    if (!h) { printf("dlopen failed: %s\n", dlerror()); return 1; }
    int (*f)(void) = (int (*)(void))dlsym(h, "plugin_sees");
    printf("deepbind plugin %s\n", f && f() ? "sees Ubuntu's file" : "does not see Ubuntu's file");
    return 0;
}
EOC
out=$(run "$work/load_deepbind")
check "a library loaded with RTLD_DEEPBIND still goes through the hook (PHP's extensions)" test "$out" = "deepbind plugin sees Ubuntu's file"
[ "$out" = "deepbind plugin sees Ubuntu's file" ] || echo "        got: $out"

# Locks on a memfd: Android's SELinux policy refuses them (EACCES), and PHP keeps its opcache lock in
# one ("php -S": Cannot create lock - Permission denied). CORTEX_MEMFD_LOCKS=deny makes the hook act
# as on Android; the lock is then taken on a file of its own, which a forked child shares.
prog memfd_lock <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
static int try_lock(int fd) { // 1: taken, 0: someone else holds it
    struct flock try = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 1 };
    return fcntl(fd, F_SETLK, &try) == 0;
}
int main(void) {
    int fd = memfd_create("opcache_lock", MFD_CLOEXEC);
    if (fd < 0) { perror("memfd_create"); return 2; }
    struct flock lock = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 1 };
    int rc = fcntl(fd, F_SETLKW, &lock);
    printf("lock %d %s\n", rc, rc ? strerror(errno) : "taken");
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        int held = !try_lock(fd);
        struct flock who = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 1 };
        int asked = fcntl(fd, F_GETLK, &who);
        printf("child: %s, holder %s\n", held ? "refused" : "got it too", asked == 0 && who.l_type == F_WRLCK && who.l_pid == getppid() ? "is the parent" : "unknown");
        fflush(stdout);
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    lock.l_type = F_UNLCK;
    rc = fcntl(fd, F_SETLK, &lock);
    printf("unlock %d\n", rc);

    // forked before either of them locked it: both still meet on the same lock
    int early = memfd_create("early", MFD_CLOEXEC);
    int to_child[2], to_parent[2];
    if (pipe(to_child) != 0 || pipe(to_parent) != 0) return 3;
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        char c;
        int mine = try_lock(early);
        if (write(to_parent[1], "x", 1) != 1 || read(to_child[0], &c, 1) != 1) _exit(1);
        _exit(mine ? 0 : 7);
    }
    char c;
    if (read(to_parent[0], &c, 1) != 1) return 4;
    int parent_got = try_lock(early); // the child holds it now
    // through a second descriptor of the memfd it is the same lock
    int alias = dup(early);
    int alias_got = try_lock(alias);
    if (write(to_child[1], "x", 1) != 1) return 5;
    waitpid(pid, &status, 0);
    printf("early fork: child %s, parent %s, alias %s\n", WIFEXITED(status) && WEXITSTATUS(status) == 0 ? "locked" : "failed",
           parent_got ? "got it too" : "refused", alias_got ? "got it too" : "refused");

    // closing the memfd gives its locks up, as closing a file does
    int closing = memfd_create("closing", MFD_CLOEXEC);
    int copy = dup(closing);
    rc = try_lock(closing);
    close(copy);
    fflush(stdout);
    pid = fork();
    if (pid == 0) _exit(try_lock(closing) ? 0 : 7);
    waitpid(pid, &status, 0);
    printf("after close: locked %d, child %s\n", rc, WIFEXITED(status) && WEXITSTATUS(status) == 0 ? "locked" : "refused");

    int other = memfd_create("second", MFD_CLOEXEC);
    rc = flock(other, LOCK_EX | LOCK_NB);
    int rc2 = flock(other, LOCK_UN);
    printf("flock %d %d\n", rc, rc2);
    // a file that is not a memfd is not touched, and a refusal of another kind stays one
    rc = fcntl(-1, F_SETLK, &lock);
    int bad = errno;
    printf("bad fd %d %s\n", rc, bad == EBADF ? "EBADF" : "other");
    return 0;
}
EOC
mkdir -p "$work/root/tmp"
out=$( (cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" CORTEX_MEMFD_LOCKS=deny timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
  --preload "$work/hook.so" --library-path "$cross" "$work/memfd_lock" 2>&1 | grep -v "cannot be preloaded") )
want="lock 0 taken
child: refused, holder is the parent
unlock 0
early fork: child locked, parent refused, alias refused
after close: locked 1, child locked
flock 0 0
bad fd -1 EBADF"
check "a memfd can be locked where Android refuses it: children share the lock, closing gives it up" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# Users other than root (ids.c): a process that changes its ids is that user for itself and for the
# programs it starts, an ordinary user cannot take root back, and chown() gives a file an owner the
# other processes see. PostgreSQL needs all of it (pg_createcluster, then the server as postgres).
prog ids_child <<'EOC'
#include <stdio.h>
#include <unistd.h>
int main(void) {
    printf("child uid=%u euid=%u gid=%u\n", (unsigned)getuid(), (unsigned)geteuid(), (unsigned)getgid());
    return 0;
}
EOC
prog ids_main <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
static void start(const char *prog, char *const *env) {
    pid_t pid = fork();
    if (pid == 0) {
        char *args[] = { (char *)prog, NULL };
        execve(prog, args, env);
        _exit(3);
    }
    waitpid(pid, NULL, 0);
}
int main(void) {
    struct stat st;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("start uid=%u\n", (unsigned)getuid());
    int fd = open("/tmp/owned", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    close(fd);
    chown("/tmp/owned", 65534, 65534);
    stat("/tmp/owned", &st);
    printf("chown: %u:%u\n", (unsigned)st.st_uid, (unsigned)st.st_gid);
    rename("/tmp/owned", "/tmp/owned2");
    stat("/tmp/owned2", &st);
    printf("renamed: %u:%u\n", (unsigned)st.st_uid, (unsigned)st.st_gid);
    unlink("/tmp/owned2");
    fd = open("/tmp/owned2", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    close(fd);
    stat("/tmp/owned2", &st);
    printf("made again: %u:%u\n", (unsigned)st.st_uid, (unsigned)st.st_gid);
    gid_t g = 65534;
    if (setgroups(1, &g) || setgid(65534) || seteuid(65534)) printf("drop failed\n");
    printf("seteuid: uid=%u euid=%u\n", (unsigned)getuid(), (unsigned)geteuid());
    if (seteuid(0)) printf("seteuid back failed\n");
    if (setuid(65534)) printf("setuid failed\n");
    printf("setuid: uid=%u euid=%u\n", (unsigned)getuid(), (unsigned)geteuid());
    errno = 0;
    int r = setuid(0);
    printf("setuid(0) again: %d %s\n", r, errno == EPERM ? "EPERM" : "other");
    fd = open("/tmp/mine", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    close(fd);
    stat("/tmp/mine", &st);
    printf("made by nobody: %u:%u\n", (unsigned)st.st_uid, (unsigned)st.st_gid);
    errno = 0;
    r = chown("/tmp/owned2", 65534, -1);
    printf("chown of root's file: %d %s\n", r, errno == EPERM ? "EPERM" : "other");
    unlink("/tmp/mine");
    unlink("/tmp/owned2");
    char *empty[] = { NULL };
    start("/bin/ids_child", empty);
    char *forged[] = { "CORTEX_IDS=0,0,0:0,0,0", NULL };
    start("/bin/ids_child", forged);
    char *become[] = { "CORTEX_BECOME=root", NULL };
    start("/bin/ids_child", become);
    start("/bin/become_script", become);
    return 0;
}
EOC
cp "$work/ids_child" "$work/root/bin/ids_child"
printf '#!/bin/ids_child\n' > "$work/root/bin/become_script"
chmod 755 "$work/root/bin/become_script"
out=$(run "$work/ids_main")
want="start uid=0
chown: 65534:65534
renamed: 65534:65534
made again: 0:0
seteuid: uid=0 euid=65534
setuid: uid=65534 euid=65534
setuid(0) again: -1 EPERM
made by nobody: 65534:65534
chown of root's file: -1 EPERM
child uid=65534 euid=65534 gid=65534
child uid=65534 euid=65534 gid=65534
child uid=0 euid=0 gid=0
child uid=0 euid=0 gid=0"
check "a process becomes another user, keeps it across exec, and chown gives files owners" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# Programs that export their own getenv/setenv (GNU bash 5.3) must not have their pre-main
# setenv() called by our constructor, or their getenv() hides environ and drops CORTEX_IDS when
# started with a clean environment (e.g. sshd -> bash). Also verify LOCPATH propagation.
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -rdynamic -o "$work/bash_env_shadow" -x c - <<'EOC'
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_table_created = 0;

char *getenv(const char *name) {
    if (g_table_created) return NULL;
    extern char **environ;
    if (!name || !environ) return NULL;
    size_t n = strlen(name);
    for (char **e = environ; *e; e++) {
        if (strncmp(*e, name, n) == 0 && (*e)[n] == '=') return *e + n + 1;
    }
    return NULL;
}

int setenv(const char *name, const char *value, int overwrite) {
    (void)name; (void)value; (void)overwrite;
    g_table_created = 1;
    return 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("shadow=%d uid=%u euid=%u gid=%u\n", g_table_created,
           (unsigned)getuid(), (unsigned)geteuid(), (unsigned)getgid());
    pid_t pid = fork();
    if (pid == 0) {
        char *args[] = { (char *)"/bin/ids_child", NULL };
        char *empty[] = { NULL };
        execve("/bin/ids_child", args, empty);
        _exit(3);
    }
    waitpid(pid, NULL, 0);
    return 0;
}
EOC
out=$(env -i CORTEX_ROOT="$work/root" CORTEX_IDS="1000,1000,1000:1000,1000,1000:1000,27" \
  timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
  --preload "$work/hook.so" --library-path "$cross" "$work/bash_env_shadow" 2>&1 | grep -v "cannot be preloaded")
want="shadow=0 uid=1000 euid=1000 gid=1000
child uid=1000 euid=1000 gid=1000"
check "CORTEX_IDS survives main-executable getenv/setenv interposition (bash 5.3 under clean env)" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# A port below 1024 is root's and Android refuses it to an app: the server gets the port 8000 above
# it, and a connection to the low port on this phone reaches it. (Run as root, the port is free.)
prog low_port <<'EOC'
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
int main(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(81);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) { perror("bind"); return 1; }
    listen(s, 1);
    socklen_t len = sizeof(a);
    getsockname(s, (struct sockaddr *)&a, &len);
    int port = ntohs(a.sin_port);
    int c = socket(AF_INET, SOCK_STREAM, 0);
    a.sin_port = htons(81);
    int r = connect(c, (struct sockaddr *)&a, sizeof(a));
    // A non-blocking client (curl) learns the result later, from SO_ERROR
    int n = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    int nr = connect(n, (struct sockaddr *)&a, sizeof(a));
    struct pollfd p = { n, POLLOUT, 0 };
    poll(&p, 1, 5000);
    int err = -1;
    socklen_t el = sizeof(err);
    getsockopt(n, SOL_SOCKET, SO_ERROR, &err, &el);
    printf("port %s, connect %d, non-blocking %s\n", port == 81 || port == 8081 ? "81 or 8081" : "other", r,
           (nr == 0 || errno == EINPROGRESS) && err == 0 ? "connected" : "refused");
    return 0;
}
EOC
out=$(run "$work/low_port" 2>&1 | grep -v "^cortex: port")
check "a server on a port below 1024 gets one 8000 above it, and a connection to the low port reaches it" test "$out" = "port 81 or 8081, connect 0, non-blocking connected"
[ "$out" = "port 81 or 8081, connect 0, non-blocking connected" ] || echo "        got: $out"

# 32-bit ARM: Ubuntu builds with a 64-bit time_t and off_t, so a program's stat() is
# __stat64_time64, and the hook's function of that name must call the C library's of that name: it
# called the old 32-bit stat, whose struct stat is laid out otherwise (a 12345-byte file had a size
# of 53021371269120, and dpkg and every other program saw nonsense).
armcross=/usr/arm-linux-gnueabihf/lib
if command -v arm-linux-gnueabihf-gcc >/dev/null 2>&1 && command -v qemu-arm >/dev/null 2>&1 && [ -e "$armcross/ld-linux-armhf.so.3" ]; then
  arm-linux-gnueabihf-gcc -std=gnu11 -shared -fPIC -O3 -w -o "$work/hook-arm.so" "$here/app/src/main/cpp/cortex-hook.c" -ldl
  arm-linux-gnueabihf-gcc -std=gnu11 -O2 -w -o "$work/stat32" -x c - <<'EOC'
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
int main(void) {
    struct stat a, b, c, d;
    int fd = open("f32", O_RDONLY);
    int r = stat("f32", &a) | lstat("f32", &b) | fstat(fd, &c) | fstatat(AT_FDCWD, "f32", &d, 0);
    printf("%d %lld %lld %lld %lld\n", r, (long long)a.st_size, (long long)b.st_size, (long long)c.st_size, (long long)d.st_size);
    return 0;
}
EOC
  head -c 12345 /dev/zero > "$work/f32"
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-arm "$armcross/ld-linux-armhf.so.3" \
    --preload "$work/hook-arm.so" --library-path "$armcross" "$work/stat32" 2>&1 | grep -v "cannot be preloaded")
  check "32-bit ARM: stat(), lstat(), fstat() and fstatat() give the 64-bit layout the program has" test "$out" = "0 12345 12345 12345 12345"
  [ "$out" = "0 12345 12345 12345 12345" ] || echo "        got: $out"
else
  echo "  skip  32-bit ARM checks (no arm-linux-gnueabihf-gcc or qemu-arm)"
fi

# #81: executing a shebang script via relative symlink, absolute symlink, or backing path spelling
# passes the Ubuntu-visible path (never $CORTEX_ROOT/...) to the interpreter.
mkdir -p "$work/root/usr/local/bin" "$work/root/usr/local/lib/pkg" "$work/root/bin"
cp -f "$cross/libc.so.6" "$work/root/lib/ld-dummy" 2>/dev/null || true
prog argdump <<'EOC'
#include <stdio.h>
int main(int argc, char **argv) {
    for (int i = 0; i < argc; i++) printf("%d:%s\n", i, argv[i]);
    return 0;
}
EOC
cp -f "$work/argdump" "$work/root/usr/local/bin/argdump"
chmod +x "$work/root/usr/local/bin/argdump"
cat > "$work/root/usr/local/lib/pkg/entry.sh" <<'EOS'
#!/usr/local/bin/argdump
EOS
chmod +x "$work/root/usr/local/lib/pkg/entry.sh"
ln -sf "../lib/pkg/entry.sh" "$work/root/usr/local/bin/rel-entry"
ln -sf "/usr/local/lib/pkg/entry.sh" "$work/root/usr/local/bin/abs-entry"
prog spawn_script_check <<'EOC'
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
static void run_one(const char *path) {
    pid_t pid = fork();
    if (pid == 0) {
        char *const argv[] = { (char *)path, "arg1", NULL };
        execv(path, argv);
        _exit(127);
    }
    int st = 0;
    waitpid(pid, &st, 0);
}
int main(void) {
    run_one("/usr/local/bin/abs-entry");
    run_one("/usr/local/bin/rel-entry");
    char backing[4096];
    snprintf(backing, sizeof(backing), "%s/usr/local/bin/rel-entry", getenv("CORTEX_ROOT"));
    run_one(backing);
    return 0;
}
EOC
out=$(cd "$work/root/usr/local/bin" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
  --preload "$work/hook.so" --library-path "$cross" "$work/spawn_script_check" 2>&1 | grep -v "cannot be preloaded")
want="0:/usr/local/bin/argdump
1:/usr/local/bin/abs-entry
2:arg1
0:/usr/local/bin/argdump
1:/usr/local/bin/rel-entry
2:arg1
0:/usr/local/bin/argdump
1:/usr/local/bin/rel-entry
2:arg1"
check "shebang script execution through relative symlink or backing path keeps Ubuntu-visible path (#81)" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# A program made with Bun (opencode, Kilo, Claude Code) opens directories with system calls of its own:
# the working directory the hook gives it must be the real one, which exists for those calls ("Location
# not found: /home" in opencode 2). Bun's programs are known by the versions of their exported symbols
# ("BUN_1.2"); any other program keeps seeing the Ubuntu path, from getcwd() and /proc/self/cwd alike.
cat > "$work/cwd_check.c" <<'EOC'
#include <stdio.h>
#include <unistd.h>
void bun_marker(void) {}
int main(void) {
    char cwd[4096], link[4096];
    ssize_t n = readlink("/proc/self/cwd", link, sizeof(link) - 1);
    link[n > 0 ? n : 0] = '\0';
    printf("%s %s\n", getcwd(cwd, sizeof(cwd)) ? cwd : "-", link);
    return 0;
}
EOC
printf 'BUN_1.2 { global: bun_marker; local: *; };\n' > "$work/bun.map"
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -o "$work/cwd_plain" "$work/cwd_check.c" || { echo "cwd_plain did not build"; exit 1; }
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -rdynamic -Wl,--version-script="$work/bun.map" -o "$work/cwd_bun" "$work/cwd_check.c" ||
  { echo "cwd_bun did not build"; exit 1; }
mkdir -p "$work/root/home/cortex/proj"
cwd_of() {
  (cd "$work/root/home/cortex/proj" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
    --preload "$work/hook.so" --library-path "$cross" "$work/$1" "${@:2}" 2>&1 | grep -v "cannot be preloaded")
}
out=$(cwd_of cwd_plain)
check "a program sees its working directory in the rootfs as Ubuntu's path" test "$out" = "/home/cortex/proj /home/cortex/proj"
out=$(cwd_of cwd_bun)
want="$work/root/home/cortex/proj $work/root/home/cortex/proj"
check "a program made with Bun gets the real path, from getcwd() and /proc/self/cwd" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# Unless its own system calls with a path can be made to map them (#100): each "mov x8, #nr; svc #0"
# of the program becomes a branch to code that maps the path, makes the call and comes back with every
# register but x0 as it was (the flags, x9, x10 and the vector registers here). The program then sees
# the rootfs's paths as every other one does. With CORTEX_BUN_RAW_PATHS=0 it is left as it was.
printf 'bun-raw-ok\n' > "$work/root/etc/cortex-bun-test"
cat > "$work/bun_raw.c" <<'EOC'
#include <stdio.h>
#include <string.h>
#include <unistd.h>
void bun_marker(void) {}
#define RAW(nr, a, b, c, d, z, sum, v) ({                                                            \
    register long x0 __asm__("x0") = (long)(a);                                                       \
    register long x1 __asm__("x1") = (long)(b);                                                       \
    register long x2 __asm__("x2") = (long)(c);                                                       \
    register long x3 __asm__("x3") = (long)(d);                                                       \
    __asm__ volatile("fmov d16, %[five]\n\tmov x9, #7\n\tmov x10, #9\n\tcmp xzr, xzr\n\t"              \
                     "mov x8, #" #nr "\n\tsvc #0\n\tcset %[zz], eq\n\tadd %[ss], x9, x10\n\tfmov %[vv], d16" \
                     : "+r"(x0), [zz] "=&r"(z), [ss] "=&r"(sum), [vv] "=&r"(v)                          \
                     : "r"(x1), "r"(x2), "r"(x3), [five] "r"(0x4014000000000000L)                       \
                     : "x8", "x9", "x10", "v16", "memory", "cc");                                       \
    x0; })
int main(void) {
    long z, sum, v, okregs = 1;
    char buf[256], cwd[4096], link[4096];
    long fd = RAW(56, -100, "/etc/cortex-bun-test", 0, 0, z, sum, v);
    okregs &= z == 1 && sum == 16 && v == 0x4014000000000000L;
    long n = fd >= 0 ? read((int)fd, buf, sizeof(buf) - 1) : -1;
    buf[n > 0 ? n : 0] = '\0';
    printf("open %s", fd >= 0 ? buf : "failed\n");
    printf("stat %ld\n", RAW(79, -100, "/etc/cortex-bun-test", buf, 0, z, sum, v));
    okregs &= z == 1 && sum == 16 && v == 0x4014000000000000L;
    printf("access %ld\n", RAW(48, -100, "/etc/no-such-file", 0, 0, z, sum, v));
    okregs &= z == 1 && sum == 16 && v == 0x4014000000000000L;
    printf("registers %s\n", okregs ? "kept" : "changed");
    char fdl[64];
    snprintf(fdl, sizeof(fdl), "/proc/self/fd/%ld", fd);
    ssize_t l = fd >= 0 ? readlink(fdl, link, sizeof(link) - 1) : -1;
    link[l > 0 ? l : 0] = '\0';
    printf("cwd %s\nfd %s\n", getcwd(cwd, sizeof(cwd)) ? cwd : "-", link);
    long cl = RAW(17, cwd, sizeof(cwd), 0, 0, z, sum, v);
    printf("raw cwd %s %ld\n", cl > 0 ? cwd : "-", cl > 0 ? (long)strlen(cwd) + 1 == cl : cl);
    long ll = RAW(78, -100, fdl, link, sizeof(link) - 1, z, sum, v);
    link[ll > 0 ? ll : 0] = '\0';
    printf("raw fd %s\n", link);
    return 0;
}
EOC
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -rdynamic -Wl,--version-script="$work/bun.map" -o "$work/bun_raw" "$work/bun_raw.c" ||
  { echo "bun_raw did not build"; exit 1; }
out=$(cwd_of bun_raw)
want="open bun-raw-ok
stat 0
access -2
registers kept
cwd /home/cortex/proj
fd /etc/cortex-bun-test
raw cwd /home/cortex/proj 1
raw fd /etc/cortex-bun-test"
check "the system calls of a program made with Bun see the rootfs's paths, and so does the program (#100)" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
out=$(cd "$work/root/home/cortex/proj" && env -i CORTEX_ROOT="$work/root" HOME="$work" CORTEX_BUN_RAW_PATHS=0 timeout 60 qemu-aarch64 \
        "$cross/ld-linux-aarch64.so.1" --preload "$work/hook.so" --library-path "$cross" "$work/bun_raw" 2>&1 | grep -v "cannot be preloaded")
want="open failed
stat -2
access -2
registers kept
cwd $work/root/home/cortex/proj
fd 
raw cwd $work/root/home/cortex/proj 1
raw fd "
check "CORTEX_BUN_RAW_PATHS=0 leaves them as they were, with the real working directory" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# Any other program's own system calls are mapped the same way (#105: cargo's rustix renames a file into
# /home with renameat; #101: a cgo Go program's fork/exec). As the hook's readlink() does for such a
# program, a /proc/self/fd link keeps the real path. CORTEX_RAW_PATHS=0 leaves them as they were.
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -o "$work/raw_plain" "$work/bun_raw.c" || { echo "raw_plain did not build"; exit 1; }
out=$(cwd_of raw_plain)
want="open bun-raw-ok
stat 0
access -2
registers kept
cwd /home/cortex/proj
fd $work/root/etc/cortex-bun-test
raw cwd /home/cortex/proj 1
raw fd $work/root/etc/cortex-bun-test"
check "the system calls of any other dynamic program see the rootfs's paths as well (#105)" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
out=$(cd "$work/root/home/cortex/proj" && env -i CORTEX_ROOT="$work/root" HOME="$work" CORTEX_RAW_PATHS=0 timeout 60 qemu-aarch64 \
        "$cross/ld-linux-aarch64.so.1" --preload "$work/hook.so" --library-path "$cross" "$work/raw_plain" 2>&1 | grep -v "cannot be preloaded")
want="open failed
stat -2
access -2
registers kept
cwd /home/cortex/proj
fd 
raw cwd $work/root/home/cortex/proj 1
raw fd "
check "CORTEX_RAW_PATHS=0 leaves them as they were" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# A program whose code is in two segments with no access between them (PHP's, #110): each one is looked
# through by itself, the hole is not read (php -v died of SIGSEGV), and a call in the second is mapped.
cat > "$work/seg2.c" <<'EOC'
#include <stdio.h>
#include <unistd.h>
__attribute__((section("farcode"), noinline)) long far_open(const char *p) {
    register long x0 __asm__("x0") = -100;
    register long x1 __asm__("x1") = (long)p;
    register long x2 __asm__("x2") = 0;
    __asm__ volatile("mov x8, #56\n\tsvc #0" : "+r"(x0) : "r"(x1), "r"(x2) : "x8", "memory", "cc");
    return x0;
}
int main(void) {
    char buf[64] = {0};
    long fd = far_open("/etc/cortex-bun-test");
    long n = fd >= 0 ? read((int)fd, buf, sizeof(buf) - 1) : -1;
    printf("far open %s", n > 0 ? buf : "failed\n");
    return 0;
}
EOC
aarch64-linux-gnu-gcc -O2 -w -o "$work/seg2" "$work/seg2.c" -Wl,--section-start=farcode=0x600000 || { echo "seg2 did not build"; exit 1; }
out=$(cwd_of seg2)
check "a program with its code in two segments and a hole between them starts, and its calls are mapped (#110)" test "$out" = "far open bun-raw-ok"
[ "$out" = "far open bun-raw-ok" ] || echo "$out" | sed 's/^/        /'

# A library a program loads with dlopen() and its own system calls: Node's and Bun's native modules
# (Rolldown's, which Vite 8 uses, looked for vite.config.ts with a statx() of its own, #109)
cat > "$work/rawlib.c" <<'EOC'
long lib_open(const char *p) {
    register long x0 __asm__("x0") = -100;
    register long x1 __asm__("x1") = (long)p;
    register long x2 __asm__("x2") = 0;
    __asm__ volatile("mov x8, #56\n\tsvc #0" : "+r"(x0) : "r"(x1), "r"(x2) : "x8", "memory", "cc");
    return x0;
}
EOC
cat > "$work/dlraw.c" <<'EOC'
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>
int main(int argc, char **argv) {
    void *h = dlopen(argv[1], RTLD_NOW);
    long (*f)(const char *) = h ? (long (*)(const char *))dlsym(h, "lib_open") : NULL;
    char buf[64] = {0};
    long fd = f ? f("/etc/cortex-bun-test") : -1;
    long n = fd >= 0 ? read((int)fd, buf, sizeof(buf) - 1) : -1;
    printf("library open %s", n > 0 ? buf : "failed\n");
    return 0;
}
EOC
mkdir -p "$work/root/usr/lib"
aarch64-linux-gnu-gcc -O2 -w -shared -fPIC -o "$work/root/usr/lib/rawlib.so" "$work/rawlib.c" && aarch64-linux-gnu-gcc -O2 -w -o "$work/dlraw" "$work/dlraw.c" -ldl ||
  { echo "dlraw did not build"; exit 1; }
out=$(cwd_of dlraw /usr/lib/rawlib.so 2>&1)
check "the system calls of a library loaded with dlopen() see the rootfs's paths (#109)" test "$out" = "library open bun-raw-ok"
[ "$out" = "library open bun-raw-ok" ] || echo "$out" | sed 's/^/        /'

# A directory a user's program makes with a call of its own is that user's when the program looks at
# it again with one: Bun's bun-node directory in /tmp was root's the second time and refused (#109)
cat > "$work/rawown.c" <<'EOC'
#include <stdio.h>
#include <sys/stat.h>
#define RAW4(nr, a, b, c, d) ({ register long x0 __asm__("x0") = (long)(a); register long x1 __asm__("x1") = (long)(b); \
    register long x2 __asm__("x2") = (long)(c); register long x3 __asm__("x3") = (long)(d); \
    __asm__ volatile("mov x8, #" #nr "\n\tsvc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "x8", "memory", "cc"); x0; })
int main(void) {
    struct stat st;
    long m = RAW4(34, -100, "/tmp/rawown", 0700, 0);
    long r = RAW4(79, -100, "/tmp/rawown", &st, 0x100);
    printf("mkdir %ld stat %ld uid %u\n", m, r, (unsigned)st.st_uid);
    return 0;
}
EOC
aarch64-linux-gnu-gcc -O2 -w -o "$work/rawown" "$work/rawown.c" || { echo "rawown did not build"; exit 1; }
mkdir -p "$work/root/tmp"
rm -rf "$work/root/tmp/rawown"
out=$(env -i CORTEX_ROOT="$work/root" HOME="$work" CORTEX_IDS=1000,1000,1000:1000,1000,1000:1000 timeout 60 qemu-aarch64 \
        "$cross/ld-linux-aarch64.so.1" --preload "$work/hook.so" --library-path "$cross" "$work/rawown" 2>&1 | grep -v "cannot be preloaded")
check "a directory made with a call of its own is the user's, as the program's own stat() shows it (#109)" test "$out" = "mkdir 0 stat 0 uid 1000"
[ "$out" = "mkdir 0 stat 0 uid 1000" ] || echo "$out" | sed 's/^/        /'

# Ubuntu's sudo and su cannot work in an app (setuid, "no new privileges"): whatever PATH found them,
# Cortex's in /usr/local/bin start instead (#96). A script in their place is left alone.
mkdir -p "$work/root/usr/local/bin" "$work/root/usr/bin"
for who in ubuntu cortex; do
  printf '#include <stdio.h>\nint main(int c, char **v){ printf("%s %%s\\n", v[0]); return 0; }\n' "$who" |
    aarch64-linux-gnu-gcc -O2 -w -o "$work/sudo_$who" -x c - || { echo "sudo_$who did not build"; exit 1; }
done
cp "$work/sudo_ubuntu" "$work/root/usr/bin/sudo"
cp "$work/sudo_cortex" "$work/root/usr/local/bin/sudo"
prog sudo_starter <<'EOC'
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
int main(void) {
    char *a[] = {"sudo", NULL};
    pid_t pid;
    if (posix_spawn(&pid, "/usr/bin/sudo", NULL, NULL, a, environ) == 0) waitpid(pid, NULL, 0);
    fflush(stdout);
    execv("//usr/bin/./sudo", a);
    perror("execv");
    return 1;
}
EOC
out=$(run "$work/sudo_starter")
check "Ubuntu's sudo, however spelled, starts Cortex's (#96)" test "$out" = "cortex sudo
cortex sudo"
[ "$out" = "cortex sudo
cortex sudo" ] || echo "$out" | sed 's/^/        /'

# A relative path that climbs to the rootfs's "/" from a directory in the rootfs is followed from the
# directory as the program sees it: gyp writes "../../../../data/data/<app>/files/cortex/home/x" from
# "/home/projects/m", and the kernel, a few directories deeper in the real tree, did not reach "/" (#98).
mkdir -p "$work/root/home/cortex/proj/a/b"
echo climbed > "$work/root/home/cortex/climb.txt"
prog climb_rel <<'EOC'
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv) {
    char rel[4096], buf[64];
    snprintf(rel, sizeof(rel), "../../../../..%s/home/cortex/climb.txt", argv[1]);
    int fd = open(rel, O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
    buf[n > 0 ? n - 1 : 0] = '\0';
    printf("open %s\n", n > 0 ? buf : "failed");
    struct stat st;
    printf("fstatat %s\n", fstatat(AT_FDCWD, rel, &st, 0) == 0 ? "ok" : "failed");
    int dir = open(".", O_RDONLY | O_DIRECTORY);
    int fd2 = openat(dir, rel, O_RDONLY);
    printf("openat %s\n", fd2 >= 0 ? "ok" : "failed");
    printf("inside %s\n", access("../../../climb.txt", R_OK) == 0 ? "ok" : "failed");
    return 0;
}
EOC
out=$(cd "$work/root/home/cortex/proj/a/b" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
  --preload "$work/hook.so" --library-path "$cross" "$work/climb_rel" "$work/root" 2>&1 | grep -v "cannot be preloaded")
want="open climbed
fstatat ok
openat ok
inside ok"
check "a relative path that climbs to the rootfs's / is followed as the program sees it (#98)" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# res_ninit is given uninitialized memory: apt's SRV lookup passes a fresh stack struct. Leftover
# bytes that look like RES_INIT must not make the hook close that "state" first (it freed garbage
# pointers: "free(): invalid pointer" in apt's http method, #95).
cat > "$work/res_garbage.c" <<'EOC'
#include <resolv.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    struct __res_state res;
    memset(&res, 0x41, sizeof(res));
    res.options = ~0UL;
    if (res_ninit(&res) != 0) { puts("res_ninit failed"); return 1; }
    res_nclose(&res);
    puts("res_ninit ok");
    return 0;
}
EOC
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -o "$work/res_garbage" "$work/res_garbage.c" -lresolv || { echo "res_garbage did not build"; exit 1; }
out=$(run "$work/res_garbage")
check "res_ninit on uninitialized memory does not free what is in it (#95)" test "$out" = "res_ninit ok"
[ "$out" = "res_ninit ok" ] || echo "$out" | sed 's/^/        /'

# libcortex-exec.so with a musl program that loads its own loader (#90): the NDK's linux-arm64 clang,
# lld and llvm-* are built so (relinterp). The runner loads libc_musl.so itself and makes its system
# calls go through code of its own: paths of the rootfs are mapped, getcwd and /proc/self/exe give
# what the program would see. A stand-in libc_musl.so makes the calls; the program only names it.
runner_flags="-std=gnu11 -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables -fvisibility=hidden -O2 -mgeneral-regs-only -fPIC -shared -nostdlib -Wl,-e,_start -Wl,-Bsymbolic -Wl,--no-undefined -Wl,-z,max-page-size=16384"
# shellcheck disable=SC2086
aarch64-linux-gnu-gcc $runner_flags -w -o "$work/libcortex-exec.so" "$here/app/src/main/cpp/cortex-exec.c" || { echo "the runner did not build"; exit 1; }
mkdir -p "$work/root/usr/local/bin" "$work/root/etc"
printf 'hello-musl\n' > "$work/root/etc/cortex-musl-test"
cat > "$work/fake_musl.c" <<'EOC'
static long sc(long n, long a, long b, long c, long d) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
    return x0;
}
static unsigned long len(const char *s) { unsigned long n = 0; while (s[n]) n++; return n; }
static void out(const char *s, unsigned long n) { sc(64, 1, (long)s, (long)n, 0); }
static void say(const char *s) { out(s, len(s)); }
void musl_entry(void) {
    char buf[512];
    long fd = sc(56, -100, (long)"/etc/cortex-musl-test", 0, 0);       /* openat */
    long n = fd >= 0 ? sc(63, fd, (long)buf, sizeof(buf), 0) : -1;     /* read */
    if (n > 0) out(buf, (unsigned long)n); else say("open failed\n");
    n = sc(78, -100, (long)"/proc/self/exe", (long)buf, sizeof(buf));  /* readlinkat */
    say("exe="); if (n > 0) out(buf, (unsigned long)n); say("\n");
    sc(49, (long)"/etc", 0, 0, 0);                                       /* chdir */
    n = sc(17, (long)buf, sizeof(buf), 0, 0);                            /* getcwd */
    say("cwd="); if (n > 0) say(buf); say("\n");
    say(sc(79, -100, (long)"/etc/cortex-musl-test", (long)buf, 0) == 0 ? "stat ok\n" : "stat failed\n");
    say(sc(48, -100, (long)"/etc/no-such-file", 0, 0) == -2 ? "enoent ok\n" : "enoent wrong\n");
    sc(94, 0, 0, 0, 0);                                                  /* exit_group */
}
EOC
printf 'void _start(void) {}\n' > "$work/musl_prog.c"
if aarch64-linux-gnu-gcc -O2 -w -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -fPIC -shared -Wl,-soname,libc_musl.so -Wl,-e,musl_entry \
     -o "$work/root/usr/local/bin/libc_musl.so" "$work/fake_musl.c" &&
   aarch64-linux-gnu-gcc -O2 -w -nostdlib -fPIE -pie -Wl,--no-dynamic-linker -Wl,--enable-new-dtags -Wl,--no-as-needed \
     -Wl,-rpath,'$ORIGIN' -o "$work/root/usr/local/bin/musl_prog" "$work/musl_prog.c" \
     "$work/root/usr/local/bin/libc_musl.so"; then
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" CORTEX_EXEC_BIN="$work/root/usr/local/bin/musl_prog" \
          timeout 60 qemu-aarch64 "$work/libcortex-exec.so" musl_prog 2>&1)
  want="hello-musl
exe=/usr/local/bin/musl_prog
cwd=/etc
stat ok
enoent ok"
  check "a musl program's own loader is loaded and its system calls see the rootfs (#90)" test "$out" = "$want"
  [ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
else
  bad "the musl stand-in did not build"
fi

# A static glibc program (busybox-static, #104) or a static Rust one (#107) gets the same through the
# runner: its own system calls with a path are mapped, and /proc/self/exe and getcwd() give what it would
# see. Its set*id calls, which Android's seccomp kills it for, answer 0.
cat > "$work/static_prog.c" <<'EOC'
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
int main(void) {
    char buf[512];
    int fd = open("/etc/cortex-musl-test", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
    buf[n > 0 ? n : 0] = '\0';
    printf("%s", fd >= 0 ? buf : "open failed\n");
    n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    buf[n > 0 ? n : 0] = '\0';
    printf("exe=%s\n", buf);
    if (chdir("/etc") != 0) puts("chdir failed");
    printf("cwd=%s\n", getcwd(buf, sizeof(buf)) ? buf : "-");
    struct stat st;
    puts(stat("/etc/cortex-musl-test", &st) == 0 ? "stat ok" : "stat failed");
    puts(access("/etc/no-such-file", F_OK) != 0 ? "enoent ok" : "enoent wrong");
    printf("setresuid %ld\n", syscall(SYS_setresuid, 0, 0, 0));
    return 0;
}
EOC
if aarch64-linux-gnu-gcc -O2 -w -static -o "$work/root/usr/local/bin/static_prog" "$work/static_prog.c"; then
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" CORTEX_EXEC_BIN="$work/root/usr/local/bin/static_prog" \
          timeout 60 qemu-aarch64 "$work/libcortex-exec.so" static_prog 2>&1)
  want="hello-musl
exe=/usr/local/bin/static_prog
cwd=/etc
stat ok
enoent ok
setresuid 0"
  check "a static glibc program's system calls see the rootfs, through the runner (#104, #107)" test "$out" = "$want"
  [ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" CORTEX_STATIC_PATHS=0 CORTEX_EXEC_BIN="$work/root/usr/local/bin/static_prog" \
          timeout 60 qemu-aarch64 "$work/libcortex-exec.so" static_prog 2>&1 | head -1)
  check "CORTEX_STATIC_PATHS=0 leaves them as they were" test "$out" = "open failed"
else
  bad "the static program did not build"
fi

# The C library's own calls into the kernel do not pass through the hook's open/stat/unlink, so remove(),
# nftw(), ftw() and glob() got the paths of the rootfs as written: Java's File.delete() failed (and
# Gradle's build with it, #113), and nftw() and glob() found nothing under /home or /tmp (#114).
cat > "$work/libc_paths.c" <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <dirent.h>
static int seen;
static char first[256];
static int cb(const char *p, const struct stat *s, int f, struct FTW *w) {
    if (seen++ == 0) snprintf(first, sizeof first, "%s base=%d", p, w->base);
    if (strcmp(p, "/tmp/lp/d/f1") == 0) printf("nftw-leaf %s base=%s level=%d\n", p, p + w->base, w->level);
    return 0;
}
static int cb2(const char *p, const struct stat *s, int f) { seen++; return strncmp(p, "/tmp/lp", 7) != 0; }
static void mk(const char *p) { int fd = open(p, O_CREAT | O_WRONLY, 0644); if (fd >= 0) close(fd); }
int main(void) {
    mkdir("/tmp/lp", 0755); mkdir("/tmp/lp/d", 0755); mk("/tmp/lp/d/f1"); mk("/tmp/lp/d/f2"); mk("/tmp/lp/x");
    printf("remove file %d\n", remove("/tmp/lp/x"));
    printf("file gone %d\n", access("/tmp/lp/x", F_OK) != 0 && errno == ENOENT);
    mkdir("/tmp/lp/e", 0755);
    printf("remove dir %d\n", remove("/tmp/lp/e"));
    printf("remove missing %d %d\n", remove("/tmp/lp/none"), errno == ENOENT);
    seen = 0; printf("nftw %d\n", nftw("/tmp/lp/d", cb, 8, FTW_PHYS)); printf("nftw saw %d, first %s\n", seen, first);
    seen = 0; printf("ftw %d saw %d\n", ftw("/tmp/lp/d", cb2, 8), seen);
    glob_t g;
    int r = glob("/tmp/lp/d/*", 0, NULL, &g);
    printf("glob %d %zu %s\n", r, g.gl_pathc, g.gl_pathc ? g.gl_pathv[0] : "-");
    globfree(&g);
    r = glob("/tmp/lp/d/f1", 0, NULL, &g); printf("glob plain %d %zu\n", r, g.gl_pathc); globfree(&g);
    r = glob("/tmp/lp/none*", 0, NULL, &g); printf("glob none %d\n", r == GLOB_NOMATCH); globfree(&g);
    struct dirent **nl; int n = scandirat(AT_FDCWD, "/tmp/lp/d", &nl, NULL, NULL); printf("scandirat %d\n", n);
    printf("pathconf %d\n", pathconf("/tmp/lp/d", _PC_NAME_MAX) > 0);
    chdir("/tmp/lp/d");
    char *c = get_current_dir_name(); printf("get_current_dir_name %s\n", c ? c : "-");
    char b[4096]; printf("getwd %s\n", getwd(b) ? b : "-");
    long fd = syscall(SYS_openat, AT_FDCWD, "/tmp/lp/sys", O_CREAT | O_WRONLY, 0644);
    printf("syscall openat %d\n", fd >= 0);
    printf("syscall unlinkat %ld\n", syscall(SYS_unlinkat, AT_FDCWD, "/tmp/lp/sys", 0));
    return 0;
}
EOC
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -o "$work/libc_paths" "$work/libc_paths.c" 2>/dev/null || { echo "libc_paths did not build"; exit 1; }
rm -rf "$work/root/tmp/lp"
out=$(run "$work/libc_paths")
want="remove file 0
file gone 1
remove dir 0
remove missing -1 1
nftw-leaf /tmp/lp/d/f1 base=f1 level=1
nftw 0
nftw saw 3, first /tmp/lp/d base=8
ftw 0 saw 3
glob 0 2 /tmp/lp/d/f1
glob plain 0 1
glob none 1
scandirat 4
pathconf 1
get_current_dir_name /tmp/lp/d
getwd /tmp/lp/d
syscall openat 1
syscall unlinkat 0"
check "remove, nftw, ftw, glob, scandirat, pathconf, get_current_dir_name and syscall() map the rootfs's paths (#113, #114)" test "$out" = "$want"
[ "$out" = "$want" ] || { echo "        got:"; echo "$out" | sed 's/^/        /'; }
# The same on 32-bit ARM, where the C library's functions have the names of the 64-bit time_t versions
if [ -e "$work/hook-arm.so" ] && arm-linux-gnueabihf-gcc -std=gnu11 -O2 -w -o "$work/libc_paths32" "$work/libc_paths.c" 2>/dev/null; then
  rm -rf "$work/root/tmp/lp"
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-arm "$armcross/ld-linux-armhf.so.3" \
    --preload "$work/hook-arm.so" --library-path "$armcross" "$work/libc_paths32" 2>&1 | grep -v "cannot be preloaded")
  check "32-bit ARM: the same calls map the rootfs's paths (#114)" test "$out" = "$want"
  [ "$out" = "$want" ] || { echo "        got:"; echo "$out" | sed 's/^/        /'; }
fi

# The kernel names a process for the file it started, so every dynamic program that ld.so starts was
# "ld-linux-aarch6" and pidof, pgrep -x, pkill NAME and killall found none by name (#115). Here the
# emulator's file is a copy named like the loader, as the kernel sees the real one.
prog comm_name <<'EOC'
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
int main(int argc, char **argv) {
    char name[17] = {0}, file[64] = {0};
    prctl(PR_GET_NAME, name);
    FILE *f = fopen("/proc/self/comm", "r");
    if (f) { if (fgets(file, sizeof file, f)) file[strcspn(file, "\n")] = 0; fclose(f); }
    printf("%s %s %s\n", name, file, argv[0]);
    return 0;
}
EOC
if cp "$(command -v qemu-aarch64)" "$work/ld-linux-aarch64.so.1" 2>/dev/null; then
  as_ldso() { # the argument after --argv0, then what to print
    (cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 "$work/ld-linux-aarch64.so.1" "$cross/ld-linux-aarch64.so.1" \
      --preload "$work/hook.so" --library-path "$cross" --argv0 "$1" "$work/comm_name" 2>&1 | grep -v "cannot be preloaded")
  }
  check "a dynamic program is named for the name it was started as, not the loader's (#115)" test "$(as_ldso sleep)" = "sleep sleep sleep"
  check "a login shell's dash and the directories are left out of its name, which is cut at 15 characters" \
    test "$(as_ldso -/usr/bin/averyveryverylongprogramname)" = "averyveryverylo averyveryverylo -/usr/bin/averyveryverylongprogramname"
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
    --preload "$work/hook.so" --library-path "$cross" "$work/comm_name" 2>&1 | grep -v "cannot be preloaded")
  check "a process that has a name of its own is left as it is" test "${out%% *}" = "qemu-aarch64"
  [ "${out%% *}" = "qemu-aarch64" ] || echo "        got: $out"
else
  echo "  skip  process names (the emulator could not be copied)"
fi

# What /proc/PID/cmdline shows of a program ld.so runs: the loader and its options ("ld.so --preload
# HOOK --library-path DIRS --argv0 sleep /bin/gnusleep 300"), so pidof and killall5, which match the
# name in it, found no glibc program, and ps -o args showed the loader (#116). The program's own
# arguments are moved to the start of the area the kernel reads it from, and the rest is cleared. The
# emulator keeps the original command line for /proc/self/cmdline, so the area is read from memory:
# it ends where the environment starts, and is as long as the original was.
cat > "$work/cmdline_view.c" <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <link.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
extern char **environ;
int main(int argc, char **argv) {
    printf("args");
    for (int i = 0; i < argc; i++) printf(" %s", argv[i]);
    printf("\nname %s short %s\n", program_invocation_name, program_invocation_short_name);
    char buf[16384];
    size_t len = 0;
    FILE *f = fopen("/proc/self/cmdline", "r");
    if (f) { len = fread(buf, 1, sizeof buf, f); fclose(f); }
    const char *area = environ[0] - len;
    size_t off = 0;
    printf("area");
    while (off < len && area[off]) {
        printf(" %s", area + off);
        off += strlen(area + off) + 1;
    }
    int cleared = 1;
    for (size_t j = off; j < len; j++) if (area[j]) cleared = 0;
    printf("\nrest %s\n", cleared ? "cleared" : "left");
    // ld.so's name in the list of loaded objects was in that area too
    struct link_map *ld = _r_debug.r_map;
    while (ld && ld->l_addr != _r_debug.r_ldbase) ld = ld->l_next;
    const char *ld_name = ld ? strrchr(ld->l_name, '/') : NULL;
    printf("loader %s\n", ld_name && strncmp(ld_name, "/ld-linux-", 10) == 0 ? "named" : ld ? ld->l_name : "not found");
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) { exe[n] = 0; printf("exe %s\n", exe); }
    return 0;
}
EOC
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -o "$work/cmdline_view" "$work/cmdline_view.c" || { echo "cmdline_view did not build"; exit 1; }
view_cmdline() { # extra environment (NAME=VALUE, or - for none), then the loader's options and the program
  local extra=$1
  shift
  [ "$extra" = - ] && extra=CORTEX_X=1
  (cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" "$extra" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
    --preload "$work/hook.so" --library-path "$cross" "$@" 2>&1 | grep -v "cannot be preloaded")
}
out=$(view_cmdline - --argv0 sleep "$work/cmdline_view" 300 -x)
want="args sleep 300 -x
name sleep short sleep
area sleep 300 -x
rest cleared
loader named
exe $work/cmdline_view"
check "the command line is the program's own, without the loader and its options (#116)" test "$out" = "$want"
[ "$out" = "$want" ] || { echo "        got:"; echo "$out" | sed 's/^/        /'; }
out=$(view_cmdline - --argv0 /usr/bin/sleep "$work/cmdline_view" 300 | sed -n '2,4p')
want="name /usr/bin/sleep short sleep
area /usr/bin/sleep 300
rest cleared"
check "a name with a directory keeps it, and the C library's short name is the last part" test "$out" = "$want"
[ "$out" = "$want" ] || { echo "        got:"; echo "$out" | sed 's/^/        /'; }
if [ -e "$work/hook-arm.so" ] && arm-linux-gnueabihf-gcc -std=gnu11 -O2 -w -o "$work/cmdline_view32" "$work/cmdline_view.c" 2>/dev/null; then
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-arm "$armcross/ld-linux-armhf.so.3" \
    --preload "$work/hook-arm.so" --library-path "$armcross" --argv0 sleep "$work/cmdline_view32" 300 -x 2>&1 | grep -v "cannot be preloaded" | sed -n '1,5p')
  want="args sleep 300 -x
name sleep short sleep
area sleep 300 -x
rest cleared
loader named"
  check "32-bit ARM: the same command line" test "$out" = "$want"
  [ "$out" = "$want" ] || { echo "        got:"; echo "$out" | sed 's/^/        /'; }
fi
out=$(view_cmdline - "$work/cmdline_view" a "b c" | sed -n '1,3p')
want="args $work/cmdline_view a b c
name $work/cmdline_view short cmdline_view
area $work/cmdline_view a b c"
check "started as \"ld.so PROGRAM ARGS\" (no --argv0): the program's path is its name" test "$out" = "$want"
[ "$out" = "$want" ] || { echo "        got:"; echo "$out" | sed 's/^/        /'; }
out=$(view_cmdline CORTEX_NO_CMDLINE_REWRITE=1 --argv0 sleep "$work/cmdline_view" 300 | sed -n '1p;3p')
check "CORTEX_NO_CMDLINE_REWRITE=1 leaves the loader's command line" \
  sh -c 'echo "$1" | grep -q "^args sleep 300$" && echo "$1" | grep -q "^area .*ld-linux-aarch64.so.1 --preload .* --argv0 sleep .*cmdline_view 300$"' sh "$out"
[ -z "${out##*--preload*}" ] || echo "        got: $out"

if [ -e "$work/ld-linux-aarch64.so.1" ]; then
  # /proc/PID/exe of another program: its command line no longer names the file, the environment the hook
  # gave it does (CORTEX_REAL_EXE); the emulator's file is the copy named like the loader
  prog sleeper <<'EOC'
#include <unistd.h>
int main(void) { sleep(60); return 0; }
EOC
  prog exe_of <<'EOC'
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) {
    char path[64], buf[4096];
    snprintf(path, sizeof path, "/proc/%s/exe", argv[1]);
    ssize_t n = readlink(path, buf, sizeof buf - 1);
    if (n < 0) { perror("readlink"); return 1; }
    buf[n] = 0;
    printf("%s\n", buf);
    return 0;
}
EOC
  (cd "$work" && exec env -i CORTEX_ROOT="$work/root" HOME="$work" CORTEX_REAL_EXE="$work/root/usr/bin/zzz" "$work/ld-linux-aarch64.so.1" \
    "$cross/ld-linux-aarch64.so.1" --preload "$work/hook.so" --library-path "$cross" --argv0 zzz "$work/sleeper") &
  sleeper_pid=$!
  for _ in $(seq 1 50); do
    [ "$(readlink "/proc/$sleeper_pid/exe" 2>/dev/null)" = "$work/ld-linux-aarch64.so.1" ] && break
    sleep 0.1
  done
  out=$(run "$work/exe_of" "$sleeper_pid")
  kill "$sleeper_pid" 2>/dev/null
  wait "$sleeper_pid" 2>/dev/null
  check "/proc/PID/exe of a program started through the loader is still the program's file" test "$out" = "/usr/bin/zzz"
  [ "$out" = "/usr/bin/zzz" ] || echo "        got: $out"
fi

# A file with an execute bit that is no program and no script, an empty one or one without "#!": the
# kernel answers ENOEXEC, and execvp(), bash and Python's os.execv() run it with /bin/sh (or give it up)
# only for that answer. Android's kernel answers EACCES for every file of the app's storage, and
# Perl's exec, IPC::Open2 and so apt's debconf scripts (ucf.config) failed with "Permission denied"
# (#117). A file system that forbids execute shows the same here, where one can be mounted.
mkdir -p "$work/root/tmp/ne" "$work/root/bin"
ne_mounted=0
mount -t tmpfs -o noexec tmpfs "$work/root/tmp/ne" 2>/dev/null && ne_mounted=1
: > "$work/root/tmp/ne/empty.sh"
printf 'echo no-shebang\n' > "$work/root/tmp/ne/nosb.sh"
printf 'echo not-executable\n' > "$work/root/tmp/ne/mode644.sh"
chmod 755 "$work/root/tmp/ne/empty.sh" "$work/root/tmp/ne/nosb.sh"
chmod 644 "$work/root/tmp/ne/mode644.sh"
cp -f "$work/argdump" "$work/root/bin/sh" # stands for /bin/sh: it prints what it was started with
prog noexec_check <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
static const char *name(int e) {
    return e == 0 ? "ok" : e == ENOEXEC ? "ENOEXEC" : e == EACCES ? "EACCES" : e == ENOENT ? "ENOENT" : strerror(e);
}
int main(void) {
    const char *files[] = {"/tmp/ne/empty.sh", "/tmp/ne/nosb.sh", "/tmp/ne/mode644.sh", "/tmp/ne", "/tmp/ne/missing"};
    for (int i = 0; i < 5; i++) {
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            char *const argv[] = {(char *)files[i], "arg", NULL};
            execv(files[i], argv);
            printf("execv %s: %s\n", files[i], name(errno));
            fflush(stdout);
            _exit(0);
        }
        waitpid(pid, NULL, 0);
    }
    /* the emulator cannot report a failed exec of a spawned child (it has no vfork), so only the answers the hook gives */
    for (int i = 0; i < 2; i++) {
        char *const argv[] = {(char *)files[i], "arg", NULL};
        pid_t pid;
        int r = posix_spawn(&pid, files[i], NULL, NULL, argv, environ);
        printf("posix_spawn %s: %s\n", files[i], name(r));
        if (r == 0) waitpid(pid, NULL, 0);
    }
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        char *const argv[] = {"nosb.sh", "arg", NULL};
        printf("execvp with a slash\n");
        fflush(stdout);
        execvp("/tmp/ne/nosb.sh", argv);
        printf("execvp: %s\n", name(errno));
        _exit(0);
    }
    waitpid(pid, NULL, 0);
    pid = fork();
    if (pid == 0) {
        char *const argv[] = {"nosb.sh", "arg", NULL};
        setenv("PATH", "/tmp/ne", 1);
        printf("execvp in PATH\n");
        fflush(stdout);
        execvp("nosb.sh", argv);
        printf("execvp: %s\n", name(errno));
        _exit(0);
    }
    waitpid(pid, NULL, 0);
    char *const argv[] = {"nosb.sh", "arg", NULL};
    setenv("PATH", "/tmp/ne", 1);
    printf("posix_spawnp in PATH\n");
    fflush(stdout);
    int r = posix_spawnp(&pid, "nosb.sh", NULL, NULL, argv, environ);
    if (r == 0) waitpid(pid, NULL, 0);
    else printf("posix_spawnp: %s\n", name(r));
    return 0;
}
EOC
out=$(run "$work/noexec_check")
sh_args="0:/bin/sh
1:/tmp/ne/nosb.sh
2:arg"
want="execv /tmp/ne/empty.sh: ENOEXEC
execv /tmp/ne/nosb.sh: ENOEXEC
execv /tmp/ne/mode644.sh: EACCES
execv /tmp/ne: EACCES
execv /tmp/ne/missing: ENOENT
posix_spawn /tmp/ne/empty.sh: ENOEXEC
posix_spawn /tmp/ne/nosb.sh: ENOEXEC
execvp with a slash
$sh_args
execvp in PATH
$sh_args
posix_spawnp in PATH
$sh_args"
[ "$ne_mounted" = 1 ] && umount "$work/root/tmp/ne" 2>/dev/null
check "a file with an execute bit and no program or \"#!\" is ENOEXEC for execv and posix_spawn, and run by /bin/sh for execvp and posix_spawnp (#117)" test "$out" = "$want"
[ "$out" = "$want" ] || { echo "        got:"; echo "$out" | sed 's/^/        /'; }
[ "$ne_mounted" = 1 ] || echo "  note  no noexec mount here: EACCES for every file was not reproduced"

# A call that works leaves errno alone, as the C library's do (#125). Android refuses the hard links the
# hook then makes another way, and the hook looks into tables that may not be there: linkat() and link()
# left EACCES, rename() ENOENT, and musl's test suite and programs that look at errno afterwards failed.
# denied.so stands below the hook and answers as Android's kernel does.
aarch64-linux-gnu-gcc -std=gnu11 -shared -fPIC -O2 -w -o "$work/denied.so" -x c - <<'EOC' || { echo "denied.so did not build"; exit 1; }
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static int refuse(int e) { errno = e; return -1; }
static int version(const char *p) { return p && strcmp(p, "/proc/version") == 0; }
#define NEXT(f) static __typeof__(f) *next; if (!next) next = dlsym(RTLD_NEXT, #f)
int linkat(int a, const char *b, int c, const char *d, int e) { return refuse(EACCES); }
int link(const char *a, const char *b) { return refuse(EACCES); }
int renameat2(int a, const char *b, int c, const char *d, unsigned e) { return e ? refuse(EINVAL) : renameat(a, b, c, d); }
int chmod(const char *p, mode_t m) { return refuse(EPERM); }
int fchmodat(int d, const char *p, mode_t m, int f) { return refuse(EPERM); }
int open(const char *p, int f, ...) {
    va_list a; va_start(a, f); int m = va_arg(a, int); va_end(a);
    NEXT(open);
    return version(p) ? refuse(EACCES) : next(p, f, m);
}
FILE *fopen(const char *p, const char *m) { NEXT(fopen); return version(p) ? (refuse(EACCES), NULL) : next(p, m); }
int stat(const char *p, struct stat *s) { NEXT(stat); return version(p) ? refuse(EACCES) : next(p, s); }
int fstatat(int d, const char *p, struct stat *s, int f) { NEXT(fstatat); return version(p) ? refuse(EACCES) : next(d, p, s, f); }
EOC
prog errno_kept <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <unistd.h>
static int bad;
static void put(const char *p) { int f = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644); write(f, "x", 1); close(f); }
// errno is 77 before each call: it is still 77 after one that worked
#define T(call, ok) do { for (int k = 0; k < 2; k++) { unlink("b"); put("a"); errno = 77; long r = (long)(call); int e = errno; \
    if (!(r ok) || e != 77) { bad++; printf("%s: %ld, errno %d (%s)\n", #call, r, e, strerror(e)); } } } while (0)
int main(void) {
    struct stat st;
    struct utsname u;
    char buf[256];
    mkdir("/tmp/errno", 0755);
    if (chdir("/tmp/errno") != 0) return 2;
    // the tables of emulated links and of owners exist, as in a rootfs in use
    put("first"); unlink("second"); link("first", "second"); chown("first", 5, 5);
    T(link("a", "b"), == 0);
    T(link("/tmp/errno/a", "/tmp/errno/b"), == 0);
    T(linkat(AT_FDCWD, "a", AT_FDCWD, "b", 0), == 0);
    T(syscall(SYS_linkat, AT_FDCWD, "a", AT_FDCWD, "b", 0), == 0);
    T(rename("a", "b"), == 0);
    T(rename("/tmp/errno/a", "/tmp/errno/b"), == 0);
    T(renameat(AT_FDCWD, "a", AT_FDCWD, "b"), == 0);
    T(renameat2(AT_FDCWD, "a", AT_FDCWD, "b", 0), == 0);
    T(renameat2(AT_FDCWD, "a", AT_FDCWD, "b", RENAME_NOREPLACE), == 0);
    T(symlink("a", "b"), == 0);
    T(chmod("a", 04755), == 0);
    T(fchmodat(AT_FDCWD, "a", 0600, 0), == 0);
    T(chown("a", 7, 7), == 0);
    T(unlink("a"), == 0);
    T(remove("a"), == 0);
    T(stat("/proc/version", &st), == 0);
    T(fstatat(AT_FDCWD, "/proc/version", &st, 0), == 0);
    T(open("/proc/version", O_RDONLY), >= 0);
    T(fopen("/proc/version", "r"), != 0);
    T(open("a", O_RDONLY), >= 0);
    T(access("a", W_OK), == 0);
    T(uname(&u), == 0);
    T(gethostname(buf, sizeof(buf)), == 0);
    // and a call that fails still says why
    errno = 77;
    if (link("missing", "b") != -1 || errno != ENOENT) { bad++; printf("link of a missing file: errno %d\n", errno); }
    put("a"); put("b"); errno = 77;
    if (link("a", "b") != -1 || errno != EEXIST) { bad++; printf("link to a name that is there: errno %d\n", errno); }
    if (rename("missing", "b") != -1 || errno != ENOENT) { bad++; printf("rename of a missing file: errno %d\n", errno); }
    if (open("missing", O_RDONLY) != -1 || errno != ENOENT) { bad++; printf("open of a missing file: errno %d\n", errno); }
    printf("%d wrong\n", bad);
    return 0;
}
EOC
mkdir -p "$work/root/var/lib/cortex"
out=$(run "$work/errno_kept")
check "errno is left alone by calls that succeed (#125)" test "$out" = "0 wrong"
[ "$out" = "0 wrong" ] || echo "$out" | sed 's/^/        /'
out=$( (cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
  --preload "$work/hook.so $work/denied.so" --library-path "$cross" "$work/errno_kept" 2>&1) | grep -v "cannot be preloaded")
check "errno is left alone where the call is refused and done another way, as on Android (#125)" test "$out" = "0 wrong"
[ "$out" = "0 wrong" ] || echo "$out" | sed 's/^/        /'

# The auxiliary vector of a program the runner starts (#123): the kernel wrote it for the runner, and gdb,
# radare2 and Frida, which find the program and its dynamic linker with /proc/PID/auxv, found neither
# (AT_BASE was 0). Both getauxval() and the file describe the program now. (The debuggers themselves need
# ptrace, which the emulator does not have.)
cat > "$work/auxv_view.c" <<'EOC'
#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>
#include <unistd.h>
extern const ElfW(Ehdr) __ehdr_start;
extern char _start[];
extern struct r_debug _r_debug __attribute__((weak));
static int wrong;
static void view(const char *from, unsigned long type, unsigned long value) {
    unsigned long base = &_r_debug ? _r_debug.r_ldbase : 0;
    const char *name = type == AT_PHDR ? "phdr" : type == AT_BASE ? "base" : type == AT_ENTRY ? "entry" : "phnum";
    unsigned long want = type == AT_PHDR ? (unsigned long)&__ehdr_start + __ehdr_start.e_phoff : type == AT_BASE ? base :
                         type == AT_ENTRY ? (unsigned long)_start : __ehdr_start.e_phnum;
    if (value != want) printf("%s %s %#lx, not %#lx\n", from, name, value, want), wrong++;
}
int main(void) {
    static const unsigned long types[] = {AT_PHDR, AT_PHNUM, AT_BASE, AT_ENTRY};
    for (int i = 0; i < 4; i++) view("getauxval", types[i], getauxval(types[i]));
    ElfW(auxv_t) v[64];
    errno = 0;
    int fd = open("/proc/self/auxv", O_RDONLY);
    if (errno) printf("errno %d after open\n", errno), wrong++;
    int n = (int)(read(fd, v, sizeof(v)) / (ssize_t)sizeof(v[0])), seen = 0;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < 4; k++)
            if (v[i].a_type == types[k]) view("auxv", types[k], v[i].a_un.a_val), seen++;
    if (seen != 4 || n < 1 || v[n - 1].a_type != AT_NULL) printf("auxv: %d entries, %d seen\n", n, seen), wrong++;
    // The last one is where the kernel's own vector (prctl(PR_GET_AUXV)) says the path is (traced_start.h)
    const char *kernel = (const char *)getauxval(0xC0F);
    printf("execfn %s\nkernel %s\n%d wrong\n", (const char *)getauxval(AT_EXECFN), kernel ? kernel : "none", wrong);
    return 0;
}
EOC
view_auxv() { # emulator, runner, hook, libraries, their ld.so, program, its name
  # shellcheck disable=SC2086
  (cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" CORTEX_EXEC_BIN="$5" timeout 60 "$1" "$2" --preload "$3" \
    --library-path "$4" --argv0 "$7" "$6" 2>&1 | grep -v "cannot be preloaded")
}
aarch64-linux-gnu-gcc -std=gnu11 -O2 -w -o "$work/root/usr/bin/auxv_view" "$work/auxv_view.c" || { echo "auxv_view did not build"; exit 1; }
want="execfn /usr/bin/auxv_view
kernel /usr/bin/auxv_view
0 wrong"
out=$(view_auxv qemu-aarch64 "$work/libcortex-exec.so" "$work/hook.so" "$cross" "$cross/ld-linux-aarch64.so.1" "$work/root/usr/bin/auxv_view" auxv_view)
check "the auxiliary vector describes the program and its dynamic linker, for debuggers (#123)" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
# Ubuntu 26.04's coreutils is one program under many names, and asks the kernel's vector for the one it
# was started by (#124)
want="execfn other
kernel other
0 wrong"
out=$(view_auxv qemu-aarch64 "$work/libcortex-exec.so" "$work/hook.so" "$cross" "$cross/ld-linux-aarch64.so.1" "$work/root/usr/bin/auxv_view" other)
check "a program with several names finds the one it was started by in the auxiliary vector" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
if [ -e "$work/hook-arm.so" ] && arm-linux-gnueabihf-gcc -std=gnu11 -O2 -w -o "$work/root/usr/bin/auxv_view32" "$work/auxv_view.c" 2>/dev/null &&
   arm-linux-gnueabihf-gcc ${runner_flags/-mgeneral-regs-only/} -w -o "$work/libcortex-exec32.so" "$here/app/src/main/cpp/cortex-exec.c"; then
  out=$(view_auxv qemu-arm "$work/libcortex-exec32.so" "$work/hook-arm.so" "$armcross" "$armcross/ld-linux-armhf.so.3" "$work/root/usr/bin/auxv_view32" auxv_view32)
  want="execfn /usr/bin/auxv_view32
kernel /usr/bin/auxv_view32
0 wrong"
  check "the auxiliary vector describes the program on 32-bit ARM too (#123)" test "$out" = "$want"
  [ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
fi

# A dynamic program that starts itself again through /proc/self/exe, as Chromium starts its network service
# (a sandbox of its own children) and many launchers do: that link is the runner's file for the kernel, and
# the runner was asked to run itself (#127). With the runner, as on a phone.
echo "== a program that starts itself again"
prog self_again <<'EOC'
#define _GNU_SOURCE
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
static const char *const ways[] = {"execv", "thread-self", "syscall", "syscall-at", "execveat", "fexecve", "link", "spawn"};
static void again(const char *how) {
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        char *a[] = {"other-name", (char *)how, NULL};
        const char *exe = "/proc/self/exe";
        if (!strcmp(how, "execv")) execv(exe, a);
        if (!strcmp(how, "thread-self")) execv("/proc/thread-self/exe", a);
        if (!strcmp(how, "syscall")) syscall(SYS_execve, exe, a, environ);
        if (!strcmp(how, "syscall-at")) syscall(SYS_execveat, AT_FDCWD, exe, a, environ, 0);
        if (!strcmp(how, "execveat")) execveat(AT_FDCWD, exe, a, environ, 0);
        if (!strcmp(how, "fexecve")) fexecve(open(exe, O_RDONLY), a, environ);
        if (!strcmp(how, "link")) { unlink("/tmp/self_link"); symlink(exe, "/tmp/self_link"); execv("/tmp/self_link", a); }
        if (!strcmp(how, "spawn")) {
            pid_t q;
            int st = 0, e = posix_spawn(&q, exe, NULL, NULL, a, environ);
            if (e) { printf("spawn: %s\n", strerror(e)); _exit(1); }
            waitpid(q, &st, 0);
            _exit(st ? 1 : 0);
        }
        perror(how);
        _exit(9);
    }
    int st;
    waitpid(p, &st, 0);
    if (st) printf("%s: status %d\n", how, st);
}
int main(int argc, char **argv) {
    if (argc > 1) {
        char b[256];
        ssize_t n = readlink("/proc/self/exe", b, sizeof(b) - 1);
        b[n > 0 ? n : 0] = 0;
        printf("%s %s %s\n", argv[1], argv[0], b);
        return 0;
    }
    for (unsigned i = 0; i < sizeof(ways) / sizeof(ways[0]); i++) again(ways[i]);
    return 0;
}
EOC
if [ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]; then
  mkdir -p "$work/root/usr/bin" "$work/root/usr/lib"
  cp "$work/self_again" "$work/root/usr/bin/self_again"
  cp "$work/hook.so" "$work/root/usr/lib/libcortex-hook.so"
  [ -e "$work/root/lib/ld-linux-aarch64.so.1" ] || cp -L "$cross/ld-linux-aarch64.so.1" "$work/root/lib/"
  want=$(for w in execv thread-self syscall syscall-at execveat fexecve link spawn; do echo "$w other-name /usr/bin/self_again"; done)
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" CORTEX_EXEC_RUNNER="$work/libcortex-exec.so" \
    CORTEX_EXEC_BIN="$work/root/lib/ld-linux-aarch64.so.1" timeout 60 "$work/libcortex-exec.so" --preload "$work/root/usr/lib/libcortex-hook.so" \
    --library-path "$work/root/lib/aarch64-linux-gnu" --argv0 self_again "$work/root/usr/bin/self_again" 2>&1 | grep -v "cannot be preloaded")
  check "execve, execveat, fexecve, posix_spawn and syscall() of /proc/self/exe start the program again (#127)" test "$out" = "$want"
  [ "$out" = "$want" ] || echo "$out" | sed 's/^/        /' | head -12
else
  echo "  skip  a program that starts itself again (qemu-aarch64 is not registered with binfmt_misc)"
fi

# The file actions of posix_spawn(): glibc's child changes its directory and opens files with system calls of
# its own, so the hook maps the paths when they are added. libuv 1.53 starts every program with a working
# directory so: all of Neovim's plugin and language server installations ended with ENOENT (#130).
echo "== posix_spawn with a directory and files"
prog spawn_dir <<'EOC'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#ifndef P_PIDFD
#define P_PIDFD 3
#endif
static posix_spawn_file_actions_t fa;
static char *args[] = {"child-name", "child", NULL};
static void start(void) { posix_spawn_file_actions_init(&fa); }
static void go(const char *what, const char *program, int search) {
    printf("%s: ", what);
    fflush(stdout);
    pid_t pid = -1;
    int st = 0;
    int e = (search ? posix_spawnp : posix_spawn)(&pid, program, &fa, NULL, args, environ);
    // qemu-user's vfork() is a fork(): the child's error does not reach glibc, which finds exit code 127
    if (!e && waitpid(pid, &st, 0) == pid && st == 127 << 8) e = ENOENT;
    if (e) printf("%s\n", strerror(e));
    else if (st) printf("status %x\n", st);
    posix_spawn_file_actions_destroy(&fa);
}
static void put(const char *path, const char *text, int mode) {
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    write(fd, text, strlen(text));
    close(fd);
    chmod(path, mode);
}
static void show(const char *path) {
    char b[200] = "";
    int fd = open(path, O_RDONLY);
    int n = read(fd, b, sizeof(b) - 1);
    close(fd);
    printf("%s: %.*s", path, n < 0 ? 0 : n, b);
}
int main(int argc, char **argv) {
    if (argc > 1) {
        char d[4096] = "?", in[64] = "";
        getcwd(d, sizeof(d));
        const char *root = getenv("CORTEX_ROOT"); // getcwd() gives the kernel's path
        const char *shown = root && !strncmp(d, root, strlen(root)) ? d + strlen(root) : d;
        struct stat s0;
        int n = fstat(0, &s0) == 0 && S_ISREG(s0.st_mode) ? read(0, in, sizeof(in) - 1) : 0;
        printf("%s %s in %s [%.*s]\n", argv[0], argv[1], shown, n > 0 ? (int)strcspn(in, "\n") : 0, in);
        return 0;
    }
    if (argc < 1) return 1;
    mkdir("/tmp/sd", 0755);
    mkdir("/tmp/sd/bin", 0755);
    symlink("/usr/bin/spawn_dir", "/tmp/sd/bin/child");
    put("/tmp/sd/run.sh", "#!/usr/bin/spawn_dir child\n", 0755);
    put("/tmp/sd/in", "words\n", 0644);
    chdir("/tmp");

    start(); posix_spawn_file_actions_addchdir_np(&fa, "/tmp/sd"); go("chdir", "/usr/bin/spawn_dir", 0);
    int (*add)(posix_spawn_file_actions_t *, const char *) = dlsym(RTLD_DEFAULT, "posix_spawn_file_actions_addchdir");
    start(); if (add) add(&fa, "/tmp/sd"); go("chdir, by its POSIX name", "/usr/bin/spawn_dir", 0);
    start(); posix_spawn_file_actions_addchdir_np(&fa, "sd"); go("relative chdir", "/usr/bin/spawn_dir", 0);
    start(); posix_spawn_file_actions_addchdir_np(&fa, "/usr"); posix_spawn_file_actions_addchdir_np(&fa, "bin"); go("two", "./spawn_dir", 0);
    start(); posix_spawn_file_actions_addchdir_np(&fa, "/tmp/sd"); go("relative program", "bin/child", 0);
    start(); posix_spawn_file_actions_addchdir_np(&fa, "/tmp/sd"); go("script", "./run.sh", 0);
    int d = open("/tmp/sd", O_RDONLY | O_DIRECTORY);
    start(); posix_spawn_file_actions_addfchdir_np(&fa, d); go("fchdir", "bin/child", 0);
    start(); posix_spawn_file_actions_adddup2(&fa, d, 20); posix_spawn_file_actions_addfchdir_np(&fa, 20); go("fchdir of a copy", "bin/child", 0);
    close(d);
    start(); posix_spawn_file_actions_addopen(&fa, 21, "/tmp/sd", O_RDONLY | O_DIRECTORY, 0); posix_spawn_file_actions_addfchdir_np(&fa, 21);
    go("fchdir of an opened one", "bin/child", 0);
    start(); posix_spawn_file_actions_addopen(&fa, 0, "/tmp/sd/in", O_RDONLY, 0); go("open", "/usr/bin/spawn_dir", 0);
    start(); posix_spawn_file_actions_addchdir_np(&fa, "/tmp/sd"); posix_spawn_file_actions_addopen(&fa, 0, "in", O_RDONLY, 0);
    go("relative open", "/usr/bin/spawn_dir", 0);
    start(); posix_spawn_file_actions_addopen(&fa, 1, "/tmp/sd/out", O_WRONLY | O_CREAT | O_TRUNC, 0600); go("output", "/usr/bin/spawn_dir", 0);
    printf("\n");
    show("/tmp/sd/out");
    setenv("PATH", "bin", 1);
    start(); posix_spawn_file_actions_addchdir_np(&fa, "/tmp/sd"); go("search", "child", 1);
    start(); posix_spawn_file_actions_addchdir_np(&fa, "/tmp/none"); go("no directory", "/usr/bin/spawn_dir", 0);
    start(); posix_spawn_file_actions_addchdir_np(&fa, "/tmp/sd"); go("no program", "bin/none", 0);
    start(); posix_spawn_file_actions_addopen(&fa, 0, "/tmp/sd/none", O_RDONLY, 0); go("no file", "/usr/bin/spawn_dir", 0);

    // Written through one name of a hard link, read through the other (#129)
    put("/tmp/sd/h1", "one\n", 0644);
    link("/tmp/sd/h1", "/tmp/sd/h2");
    start(); posix_spawn_file_actions_addopen(&fa, 1, "/tmp/sd/h1", O_WRONLY | O_APPEND, 0); go("append", "/usr/bin/spawn_dir", 0);
    printf("\n");
    show("/tmp/sd/h2");

    // pidfd_spawn() and pidfd_spawnp(): the same with a descriptor of the process
    for (int search = 0; search < 2; search++) {
        int fd = -1;
        siginfo_t si = {0};
        start();
        posix_spawn_file_actions_addchdir_np(&fa, "/tmp/sd");
        printf("pidfd: ");
        fflush(stdout);
        int e = search ? pidfd_spawnp(&fd, "child", &fa, NULL, args, environ) : pidfd_spawn(&fd, "bin/child", &fa, NULL, args, environ);
        if (e) printf("%s\n", e == ENOSYS || e == EINVAL ? "not here" : strerror(e));
        else if (waitid(P_PIDFD, fd, &si, WEXITED) || si.si_status || si.si_code != CLD_EXITED) printf("status %d %s\n", si.si_status, strerror(errno));
        posix_spawn_file_actions_destroy(&fa);
    }
    return 0;
}
EOC
if [ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]; then
  cp "$work/spawn_dir" "$work/root/usr/bin/spawn_dir"
  want="chdir: child-name child in /tmp/sd []
chdir, by its POSIX name: child-name child in /tmp/sd []
relative chdir: child-name child in /tmp/sd []
two: child-name child in /usr/bin []
relative program: child-name child in /tmp/sd []
script: /usr/bin/spawn_dir child in /tmp/sd []
fchdir: child-name child in /tmp/sd []
fchdir of a copy: child-name child in /tmp/sd []
fchdir of an opened one: child-name child in /tmp/sd []
open: child-name child in /tmp [words]
relative open: child-name child in /tmp/sd [words]
output: 
/tmp/sd/out: child-name child in /tmp []
search: child-name child in /tmp/sd []
no directory: No such file or directory
no program: No such file or directory
no file: No such file or directory
append: 
/tmp/sd/h2: one
child-name child in /tmp []"
  out=$(cd "$work" && env -i CORTEX_ROOT="$work/root" CORTEX_EXEC_RUNNER="$work/libcortex-exec.so" \
    CORTEX_EXEC_BIN="$work/root/lib/ld-linux-aarch64.so.1" timeout 60 "$work/libcortex-exec.so" --preload "$work/root/usr/lib/libcortex-hook.so" \
    --library-path "$work/root/lib/aarch64-linux-gnu" --argv0 spawn_dir "$work/root/usr/bin/spawn_dir" 2>&1 < /dev/null | grep -v "cannot be preloaded")
  got=$(echo "$out" | grep -v "^pidfd")
  check "posix_spawn's directory, files and relative program are looked for in the rootfs (#130)" test "$got" = "$want"
  [ "$got" = "$want" ] || diff <(echo "$want") <(echo "$got") | sed 's/^/        /' | head -20
  # qemu-user has no CLONE_PIDFD
  got=$(echo "$out" | grep "^pidfd" | sort -u)
  check "pidfd_spawn and pidfd_spawnp do the same, or say that the kernel cannot" \
    test "$got" = "pidfd: child-name child in /tmp/sd []" -o "$got" = "pidfd: not here"
else
  echo "  skip  posix_spawn with a directory and files (qemu-aarch64 is not registered with binfmt_misc)"
fi

# Android 15's SELinux does not let an app open a memfd of its own again through /proc/self/fd: Firefox's
# parent process found that out and used files instead, its children did not look, and crashed on them
# (#128). A library that refuses it the same way stands for SELinux, between the hook and the C library.
echo "== a memfd that may not be opened again"
aarch64-linux-gnu-gcc -shared -fPIC -O2 -w -o "$work/refuse_memfd.so" -x c - <<'EOC' || bad "refuse_memfd did not build"
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
static int refused(const char *p) {
    char b[16];
    return p && (!strncmp(p, "/proc/", 6) || !strncmp(p, "/dev/fd/", 8)) && syscall(SYS_readlinkat, AT_FDCWD, p, b, sizeof(b)) >= 7 && !memcmp(b, "/memfd:", 7);
}
#define OPEN(name, params, dir) int name params { \
    int m = 0; \
    if (f & (O_CREAT | O_TMPFILE)) { va_list a; va_start(a, f); m = va_arg(a, int); va_end(a); } \
    if (refused(p)) { errno = EACCES; return -1; } \
    return syscall(SYS_openat, dir, p, f, m); }
OPEN(open, (const char *p, int f, ...), AT_FDCWD)
OPEN(open64, (const char *p, int f, ...), AT_FDCWD)
OPEN(openat, (int d, const char *p, int f, ...), d)
OPEN(openat64, (int d, const char *p, int f, ...), d)
EOC
prog memfd_again <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
static void try(const char *what, int r) {
    char b[8] = {0};
    int e = errno;
    ssize_t n = r < 0 ? -1 : read(r, b, 7);
    printf("%s %s %zd %s cloexec=%d\n", what, r < 0 ? strerror(e) : "ok", n, b, r < 0 ? -1 : fcntl(r, F_GETFD));
    if (r >= 0) close(r);
}
int main(void) {
    int f = memfd_create("t", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    char p[64];
    write(f, "hello", 5);
    snprintf(p, sizeof(p), "/proc/self/fd/%d", f); try("self", open(p, O_RDONLY | O_CLOEXEC));
    snprintf(p, sizeof(p), "/proc/%d/fd/%d", getpid(), f); try("pid", openat(AT_FDCWD, p, O_RDWR));
    snprintf(p, sizeof(p), "/dev/fd/%d", f); try("dev", open(p, O_RDONLY));
    snprintf(p, sizeof(p), "/proc/self/fd/%d", f);
    FILE *s = fopen(p, "r");
    char b[8] = "-";
    if (s) { fgets(b, sizeof(b), s); fclose(s); }
    printf("fopen %s\n", b);
    try("closed", open("/proc/self/fd/77", O_RDONLY));
    close(open(p, O_RDWR | O_TRUNC));
    struct stat st;
    fstat(f, &st);
    printf("truncated %d\n", (int)st.st_size);
    // Chromium's shared memory (#134): sealed for good and writable, a read-only descriptor of it
    // cannot be had, and the program is told so
    fcntl(f, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW);
    write(f, "hello", 5);
    int g = memfd_create("s", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    write(g, "hello", 5);
    fcntl(g, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW);
    snprintf(p, sizeof(p), "/proc/self/fd/%d", g); try("sealed", open(p, O_RDONLY));
    fcntl(g, F_ADD_SEALS, F_SEAL_SEAL);
    try("for good", open(p, O_RDONLY | O_CLOEXEC));
    try("to write", open(p, O_RDWR));
    g = memfd_create("w", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    write(g, "hello", 5);
    fcntl(g, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
    snprintf(p, sizeof(p), "/proc/self/fd/%d", g); try("not writable", open(p, O_RDONLY));
    return 0;
}
EOC
want="self ok 5 hello cloexec=1
pid ok 5 hello cloexec=0
dev ok 5 hello cloexec=0
fopen hello
closed No such file or directory -1  cloexec=-1
truncated 0
sealed ok 5 hello cloexec=0
for good Permission denied -1  cloexec=-1
to write ok 5 hello cloexec=0
not writable ok 5 hello cloexec=0"
memfd_out() { # the libraries to preload
  (cd "$work" && env -i CORTEX_ROOT="$work/root" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" --preload "$1" --library-path "$cross" \
    "$work/memfd_again" 2>&1 | grep -v "cannot be preloaded")
}
out=$(memfd_out "$work/refuse_memfd.so")
check "without the hook the memfd cannot be opened again (the control)" test "$(echo "$out" | head -1)" = "self Permission denied -1  cloexec=-1"
out=$(memfd_out "$work/hook.so:$work/refuse_memfd.so")
check "a program opens its memfd again through /proc/self/fd where Android refuses it (#128)" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'

# "ldconfig -p" names the libraries of the rootfs: Playwright and Python's ctypes.util.find_library() look
# there for what a program needs (#128). The rootfs's own ldconfig is a script that does nothing.
echo "== ldconfig -p, and LD_PRELOAD with a path of the rootfs"
prog ldc <<'EOC'
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
static void show(const char *how, int fd) {
    FILE *f = fdopen(fd, "r");
    char line[512];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        if (n++ == 0 && strstr(line, "libs found in cache")) printf("%s: a list\n", how);
        if (strstr(line, "libldctest.so.7")) printf("%s", line);
    }
    fclose(f);
}
int main(void) {
    char *a[] = {"ldconfig", "-p", NULL};
    int p[2], st;
    pipe(p);
    pid_t c = fork();
    if (c == 0) { dup2(p[1], 1); close(p[0]); close(p[1]); execv("/sbin/ldconfig", a); _exit(127); }
    close(p[1]);
    show("execv", p[0]);
    waitpid(c, &st, 0);
    printf("status %d\n", st);
    return 0;
}
EOC
mkdir -p "$work/root/usr/lib/aarch64-linux-gnu" "$work/root/usr/sbin" "$work/root/sbin"
aarch64-linux-gnu-gcc -shared -fPIC -Wl,-soname,libldctest.so.7 -o "$work/root/usr/lib/aarch64-linux-gnu/libldctest.so.7.1" -x c - <<<'int ldctest(void) { return 7; }'
ln -sf libldctest.so.7.1 "$work/root/usr/lib/aarch64-linux-gnu/libldctest.so.7"
printf '#!/bin/sh\nexit 0\n' | tee "$work/root/usr/sbin/ldconfig" > "$work/root/sbin/ldconfig"
chmod 755 "$work/root/usr/sbin/ldconfig" "$work/root/sbin/ldconfig"
line="	libldctest.so.7 (libc6,AArch64) => /usr/lib/aarch64-linux-gnu/libldctest.so.7"
want="execv: a list
$line
status 0"
out=$(run "$work/ldc")
check "ldconfig -p lists the libraries of the rootfs (#128)" test "$out" = "$want"
[ "$out" = "$want" ] || echo "$out" | sed 's/^/        /'
prog preload_view <<'EOC'
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
extern char **environ;
int main(int argc, char **argv) {
    if (argc == 1) {
        char *a[] = {"preload_view", "child", NULL};
        execv("/usr/bin/preload_view", a);
        perror("execv");
        return 1;
    }
    int (*f)(void) = (int (*)(void))dlsym(RTLD_DEFAULT, "ldctest");
    printf("preloaded %d\n", f ? f() : 0);
    return 0;
}
EOC
if [ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]; then
  cp "$work/preload_view" "$work/root/usr/bin/preload_view"
  cat > "$work/preload_start.c" <<'EOC'
#include <stdlib.h>
#include <unistd.h>
int main(void) {
    char *a[] = {"preload_view", "child", NULL};
    setenv("LD_PRELOAD", "/usr/lib/aarch64-linux-gnu/libldctest.so.7", 1);
    execv("/usr/bin/preload_view", a);
    return 1;
}
EOC
  aarch64-linux-gnu-gcc -O2 -w -o "$work/preload_start" "$work/preload_start.c"
  out=$(run "$work/preload_start")
  check "a library in LD_PRELOAD by its path in the rootfs is loaded" test "$out" = "preloaded 7"
  [ "$out" = "preloaded 7" ] || echo "$out" | sed 's/^/        /'
fi

# Hard links share their contents (#129): link() makes a copy where Android refuses it, and the first change of one
# of the names makes it the file of all of them. A library that refuses link() stands for Android, between
# the hook and the C library. (Everything a program can do to one of the names, seen through the others.)
echo "== hard links"
cat > "$work/refuse_link.c" <<'EOC'
#include <errno.h>
int linkat(int a, const char *b, int c, const char *d, int e) { errno = EACCES; return -1; }
int link(const char *a, const char *b) { errno = EACCES; return -1; }
EOC
aarch64-linux-gnu-gcc -shared -fPIC -O2 -w -o "$work/refuse_link.so" "$work/refuse_link.c" || bad "refuse_link did not build"
cat > "$work/hard_links.c" <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <utime.h>
static int bad, all;
static void is(int ok, const char *what) { all++; if (!ok) { bad++; printf("wrong: %s (%s)\n", what, strerror(errno)); } }
static char *text(const char *p) { // of a file, by a new open
    static char b[4][256];
    static int k;
    char *o = b[k = (k + 1) % 4];
    int fd = open(p, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, o, 255);
    if (fd >= 0) close(fd);
    if (n < 0) return "(none)";
    o[n] = 0;
    return o;
}
static int has(const char *p, const char *t) { return strcmp(text(p), t) == 0; }
static void put(const char *p, const char *t) { int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644); write(fd, t, strlen(t)); close(fd); }
static void add(const char *p, const char *t) { int fd = open(p, O_WRONLY | O_APPEND); write(fd, t, strlen(t)); close(fd); }
static struct stat at(const char *p) { struct stat st; memset(&st, 0, sizeof(st)); lstat(p, &st); return st; }
static int links(const char *p) { return (int)at(p).st_nlink; }
static int same(const char *a, const char *b) { struct stat x = at(a), y = at(b); return x.st_ino == y.st_ino && x.st_dev == y.st_dev && x.st_size == y.st_size && x.st_mode == y.st_mode && x.st_mtim.tv_sec == y.st_mtim.tv_sec && x.st_uid == y.st_uid; }
static void *writer(void *name) { for (int i = 0; i < 40; i++) add(name, "0123456789"); return 0; }
int main(void) {
    mkdir("/tmp/hl", 0755); chdir("/tmp/hl");
    // the report: append to one, read the other; both ways, and in place of the contents
    put("a", "one\n"); is(link("a", "b") == 0, "link");
    is(same("a", "b") && links("a") == 2, "two names of one file");
    add("a", "two\n"); is(has("b", "one\ntwo\n") && same("a", "b") && links("b") == 2, "what is written to the first name is under the second");
    add("b", "three\n"); is(has("a", "one\ntwo\nthree\n"), "and the other way");
    put("b", "new\n"); is(has("a", "new\n") && same("a", "b"), "and after O_TRUNC");
    is(link("b", "c") == 0 && has("c", "new\n") && links("a") == 3, "a third name, of the second");
    add("c", "c\n"); is(has("a", "new\nc\n") && has("b", "new\nc\n"), "written to the third");
    // other ways to write
    FILE *f = fopen("b", "a"); fputs("f\n", f); fclose(f); is(has("a", "new\nc\nf\n"), "fopen a");
    f = fopen("c", "r+"); fputs("N", f); fclose(f); is(has("a", "New\nc\nf\n"), "fopen r+");
    f = fopen("a", "r"); f = freopen("b", "w", f); fputs("w", f); fclose(f); is(has("c", "w"), "freopen w");
    f = fopen("c", "r"); char l[8] = {0}; fgets(l, 8, f); fclose(f); is(l[0] == 'w', "fopen r");
    is(truncate("b", 0) == 0 && at("a").st_size == 0 && at("c").st_size == 0, "truncate");
    int fd = syscall(SYS_openat, AT_FDCWD, "c", O_WRONLY, 0); write(fd, "raw", 3); close(fd); is(has("a", "raw"), "syscall(SYS_openat)");
    fd = open("b", O_RDWR); char *m = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); int fd2 = open("a", O_RDWR);
    char *m2 = mmap(0, 4096, PROT_READ, MAP_SHARED, fd2, 0); m[0] = 'M'; is(m2[0] == 'M', "a shared mapping");
    munmap(m, 4096); munmap(m2, 4096);
    is(flock(fd, LOCK_EX) == 0 && flock(fd2, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK, "flock holds under the other name"); close(fd); close(fd2);
    // what stat() says
    is(chmod("b", 0600) == 0 && (at("a").st_mode & 0777) == 0600 && same("a", "c"), "chmod");
    fd = open("c", O_RDONLY); fchmod(fd, 0640); is((at("a").st_mode & 0777) == 0640, "fchmod");
    struct timespec ts[2] = {{1000, 0}, {2000, 0}}; futimens(fd, ts); close(fd); is(at("a").st_mtim.tv_sec == 2000 && at("b").st_mtim.tv_sec == 2000, "futimens");
    struct utimbuf ub = {5, 6}; utime("b", &ub); is(at("a").st_mtim.tv_sec == 6, "utime");
    ts[1].tv_sec = 7; utimensat(AT_FDCWD, "c", ts, 0); is(at("b").st_mtim.tv_sec == 7, "utimensat");
    is(chown("b", 12, 34) == 0 && at("a").st_uid == 12 && at("c").st_gid == 34, "chown");
    struct statx x; statx(AT_FDCWD, "c", 0, STATX_BASIC_STATS, &x); struct stat s = at("a");
    is(x.stx_ino == s.st_ino && x.stx_nlink == 3 && x.stx_size == s.st_size && x.stx_uid == 12 && x.stx_mtime.tv_sec == 7, "statx");
    statx(AT_FDCWD, "b", 0, STATX_NLINK, &x); is(x.stx_nlink == 3, "statx for the links only");
    fd = open("b", O_RDONLY); fstat(fd, &s); close(fd); is(s.st_ino == at("a").st_ino && s.st_nlink == 3, "fstat");
    if (setxattr("b", "user.t", "v", 1, 0) == 0) { char v[4] = {0}; is(getxattr("a", "user.t", v, 4) == 1 && v[0] == 'v' && getxattr("c", "user.t", v, 4) == 1, "extended attributes"); }
    int in = inotify_init1(IN_NONBLOCK); inotify_add_watch(in, "c", IN_MODIFY); add("a", "!"); char ev[256]; is(read(in, ev, 256) > 0, "a watch of one name sees a change of another"); close(in);
    // names that go
    is(unlink("a") == 0 && access("a", F_OK) != 0 && has("b", "Maw!") && has("c", "Maw!") && links("b") == 2 && at("b").st_uid == 12, "unlink of a name");
    add("c", "?"); is(has("b", "Maw!?"), "and the others go on");
    put("n", "n"); is(rename("n", "b") == 0 && has("b", "n") && links("b") == 1 && has("c", "Maw!?") && links("c") == 1, "rename over a name");
    is(unlink("c") == 0 && unlink("b") == 0, "unlink of the last names");
    // the file's name goes while it is open; what is written later is under the others
    put("a", "1"); link("a", "b"); link("a", "c"); fd = open("a", O_WRONLY | O_APPEND); write(fd, "2", 1); unlink("a"); write(fd, "3", 1);
    is(at("b").st_size == 3 && links("b") == 2 && has("c", "123") && has("b", "123") && same("b", "c"), "a descriptor outlives its name"); write(fd, "4", 1); close(fd); is(has("b", "1234"), "and is still the file");
    unlink("b"); is(links("c") == 1 && has("c", "1234"), "one name left"); add("c", "5"); is(has("c", "12345"), "a file like any other"); unlink("c");
    // renames of names and of directories
    mkdir("d", 0755); put("d/a", "1"); link("d/a", "b"); add("d/a", "2"); is(rename("d", "e") == 0 && has("b", "12"), "the directory of the file is renamed");
    add("b", "3"); is(has("e/a", "123"), "and it is the same file"); is(rename("e/a", "a") == 0 && has("b", "123"), "the file is renamed"); add("b", "4"); is(has("a", "1234"), "and is found");
    is(rename("a", "b") == 0 && access("a", F_OK) == 0 && links("b") == 2, "rename of a name to another name of the file does nothing");
    put("x", "x"); is(renameat2(AT_FDCWD, "a", AT_FDCWD, "x", RENAME_EXCHANGE) == 0 && has("a", "x") && has("x", "1234") && has("b", "1234") && same("x", "b"), "RENAME_EXCHANGE");
    add("b", "5"); is(has("x", "12345") && has("a", "x"), "and after it");
    put("y", "y"); is(syscall(SYS_renameat2, AT_FDCWD, "y", AT_FDCWD, "x", 0) == 0 && has("x", "y") && has("b", "12345") && links("b") == 1, "syscall(SYS_renameat2) over the file");
    unlink("a"); unlink("b"); unlink("x"); rmdir("e");
    // a file that is written to while it is linked, and one that is linked by its descriptor
    fd = open("a", O_CREAT | O_WRONLY, 0644); write(fd, "1", 1); link("a", "b"); write(fd, "2", 1); is(has("b", "12"), "linked while it is written"); unlink("a"); write(fd, "3", 1); close(fd); is(has("b", "123") && links("b") == 1, "and its first name removed"); unlink("b");
    fd = open(".", O_TMPFILE | O_RDWR, 0644); if (fd >= 0) { write(fd, "t", 1); char p[64]; snprintf(p, 64, "/proc/self/fd/%d", fd); is(linkat(AT_FDCWD, p, AT_FDCWD, "a", AT_SYMLINK_FOLLOW) == 0 && has("a", "t") && links("a") == 1, "O_TMPFILE"); close(fd); unlink("a"); }
    // what changes nothing leaves the copies as they are
    put("a", "1"); chown("a", 5, 6); link("a", "b"); s = at("a"); is(at("b").st_uid == 5, "the owner goes with a link"); chmod("b", s.st_mode & 0777); ts[1] = s.st_mtim; utimensat(AT_FDCWD, "b", ts, 0); is(same("a", "b") && links("a") == 2, "the same mode and times");
    unlink("a"); is(links("b") == 1 && has("b", "1"), "a copy without the first"); unlink("b");
    // other processes, and threads
    put("a", ""); link("a", "b"); pid_t p[4]; for (int i = 0; i < 4; i++) if ((p[i] = fork()) == 0) { writer(i & 1 ? "a" : "b"); _exit(0); } for (int i = 0; i < 4; i++) waitpid(p[i], 0, 0);
    is(at("a").st_size == 1600 && at("b").st_size == 1600, "four processes append to two names"); unlink("a"); unlink("b");
    put("a", ""); link("a", "b"); pthread_t t[4]; for (int i = 0; i < 4; i++) pthread_create(t + i, 0, writer, i & 1 ? "a" : "b"); for (int i = 0; i < 4; i++) pthread_join(t[i], 0);
    is(at("a").st_size == 1600 && at("b").st_size == 1600, "four threads append to two names"); unlink("a"); unlink("b");
    // a program that is linked and built again in place: what is started is the new one
    put("s1", "#!/bin/ls_old\n"); chmod("s1", 0755); link("s1", "s2"); put("s1", "#!/bin/hl_echo\n"); if ((p[0] = fork()) == 0) { char *av[] = {"s2", 0}; execv("./s2", av); _exit(9); } int st; waitpid(p[0], &st, 0); is(WIFEXITED(st) && WEXITSTATUS(st) == 42, "a program under its other name"); unlink("s1"); unlink("s2");
    chdir("/"); is(rmdir("/tmp/hl") == 0, "nothing is left"); is(rmdir("/var/lib/cortex/links") == 0 || errno == ENOENT, "in the store either");
    printf("%d of %d\n", all - bad, all);
    return 0;
}
EOC
echo 'int main(void) { return 42; }' > "$work/hl_echo.c"
prog hard_links < "$work/hard_links.c"
aarch64-linux-gnu-gcc -static -O2 -o "$work/hl_echo" "$work/hl_echo.c"
mkdir -p "$work/root/bin" "$work/root/var/lib/cortex"
cp "$work/hl_echo" "$work/root/bin/hl_echo"
links_out() { # emulator, loader, hook, libraries, library that refuses link(), program
  (cd "$work" && env -i CORTEX_ROOT="$work/root" HOME="$work" timeout 60 "$1" "$2" --preload "$3:$5" --library-path "$4" "$6" 2>&1 | grep -v "cannot be preloaded")
}
out=$(links_out qemu-aarch64 "$cross/ld-linux-aarch64.so.1" "$work/hook.so" "$cross" "$work/refuse_link.so" "$work/hard_links")
check "names of one file share their contents, their mode, owner and times, and their locks (#129)" test "$out" = "53 of 53"
[ "$out" = "53 of 53" ] || echo "$out" | sed 's/^/        /'
if [ -e "$work/hook-arm.so" ]; then
  arm-linux-gnueabihf-gcc -shared -fPIC -O2 -w -o "$work/refuse_link32.so" "$work/refuse_link.c"
  arm-linux-gnueabihf-gcc -static -std=gnu11 -O2 -w -o "$work/root/bin/hl_echo" "$work/hl_echo.c"
  if arm-linux-gnueabihf-gcc -std=gnu11 -O2 -w -o "$work/hard_links32" "$work/hard_links.c" -lpthread; then
    out=$(links_out qemu-arm "$armcross/ld-linux-armhf.so.3" "$work/hook-arm.so" "$armcross" "$work/refuse_link32.so" "$work/hard_links32")
    check "and in 32-bit programs" test "$out" = "53 of 53"
    [ "$out" = "53 of 53" ] || echo "$out" | sed 's/^/        /'
  else
    bad "hard_links did not build for 32-bit ARM"
  fi
fi

# Who a static program is, and who owns the files it looks at: it asks the kernel, which said the app's
# Android user (10234), where every other program is root of the rootfs (#126). The answers, and what the
# calls that change them do, are the same for a static program (the runner makes them), a dynamic one (the
# hook), and one that makes the calls itself with the C library loaded (rustix). As on a phone, the
# kernel knows the program under an id of its own: that of a root file system made for it.
echo "== ids and owners"
cat > "$work/ids_prog.c" <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef RAW // the calls themselves in the program, as rustix makes them in Rust programs
#define SVC(n, a, b, c, d, e) ({ register long x8 __asm__("x8") = n, x0 __asm__("x0") = (long)(a), x1 __asm__("x1") = (long)(b), \
    x2 __asm__("x2") = (long)(c), x3 __asm__("x3") = (long)(d), x4 __asm__("x4") = (long)(e); \
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory", "cc"); \
    x0 < 0 ? (errno = (int)-x0, -1L) : x0; })
#define getuid() SVC(SYS_getuid, 0, 0, 0, 0, 0)
#define geteuid() SVC(SYS_geteuid, 0, 0, 0, 0, 0)
#define getgid() SVC(SYS_getgid, 0, 0, 0, 0, 0)
#define getegid() SVC(SYS_getegid, 0, 0, 0, 0, 0)
#define getresuid(a, b, c) SVC(SYS_getresuid, a, b, c, 0, 0)
#define getresgid(a, b, c) SVC(SYS_getresgid, a, b, c, 0, 0)
#define getgroups(n, l) SVC(SYS_getgroups, n, l, 0, 0, 0)
#define chown(p, u, g) SVC(SYS_fchownat, AT_FDCWD, p, u, g, 0)
#define fchown(f, u, g) SVC(SYS_fchown, f, u, g, 0, 0)
#define lstat(p, st) SVC(SYS_newfstatat, AT_FDCWD, p, st, AT_SYMLINK_NOFOLLOW, 0)
#define fstat(f, st) SVC(SYS_fstat, f, st, 0, 0, 0)
#define statx(d, p, f, m, x) SVC(SYS_statx, d, p, f, m, x)
#endif
static void ids(const char *who) {
    unsigned u[3] = {9, 9, 9}, g[3] = {9, 9, 9};
    gid_t l[40];
    getresuid(u, u + 1, u + 2);
    getresgid(g, g + 1, g + 2);
    int n = getgroups(40, l);
    printf("%s %d,%d %d,%d %u,%u,%u:%u,%u,%u", who, (int)getuid(), (int)geteuid(), (int)getgid(), (int)getegid(), u[0], u[1], u[2], g[0], g[1], g[2]);
    for (int i = 0; i < n; i++) printf(" %d", (int)l[i]);
    printf("\n");
    fflush(stdout);
}
static void own(const char *p) {
    struct stat a = {0}, b = {0};
    struct statx x = {0};
    if (lstat(p, &a) != 0) { printf("%s: %s\n", p, strerror(errno)); return; }
    int fd = open(p, O_RDONLY);
    if (fd >= 0) { fstat(fd, &b); close(fd); }
    statx(AT_FDCWD, p, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS, &x);
    printf("%s %d:%d %d:%d %d:%d\n", p, a.st_uid, a.st_gid, b.st_uid, b.st_gid, x.stx_uid, x.stx_gid);
}
static void make(const char *p) { int fd = open(p, O_CREAT | O_RDWR, 0644); if (fd >= 0) close(fd); }
int main(void) {
    ids("start");
    mkdir("/tmp/idt", 0755); mkdir("/home/idt", 0755);
    make("/tmp/idt/a"); make("/home/idt/a");
    own("/etc/idfile"); own("/tmp/idt/a"); own("/home/idt/a");
    chdir("/home/idt"); own("a"); own("."); chdir("/tmp/idt"); own("a");
    printf("chown %ld\n", (long)chown("a", 33, 34)); own("/tmp/idt/a");
    printf("rename %d\n", rename("a", "b")); own("b"); make("a"); own("a");
    int fd = open("b", O_RDONLY);
    printf("fchown %ld\n", (long)fchown(fd, 0, 7)); close(fd); own("b");
    unlink("b"); make("b"); own("b");
    long r = chown("nope", 1, 1); printf("missing %ld %s\n", r, strerror(errno));
    int st = 0;
    pid_t p = vfork();
    if (p == 0) { setgid(1000); setuid(1000); _exit(getuid() == 1000 ? 0 : 1); }
    waitpid(p, &st, 0);
    printf("vfork %d\n", st); ids("parent");
    p = fork();
    if (p == 0) {
        gid_t g[3] = {1000, 27, 5};
        printf("setgroups %d setgid %d setuid %d\n", setgroups(3, g), setgid(1000), setuid(1000)); ids("user");
        r = setuid(0); printf("back %ld %s\n", r, strerror(errno));
        make("/tmp/idt/u"); own("/tmp/idt/u"); mkdir("/tmp/idt/ud", 0755); own("/tmp/idt/ud"); symlink("x", "/tmp/idt/ul");
        struct stat l; lstat("/tmp/idt/ul", &l); printf("link %d:%d\n", l.st_uid, l.st_gid);
        make("/home/idt/u"); own("/home/idt/u");
        r = chown("/etc/idfile", 1, 1); printf("others %ld %s\n", r, strerror(errno));
        printf("chgrp %ld\n", (long)chown("/tmp/idt/u", -1, 27)); own("/tmp/idt/u");
        fflush(stdout);
        p = fork();
        if (p == 0) { ids("grandchild"); _exit(0); }
        waitpid(p, &st, 0);
        unlink("/tmp/idt/u"); rmdir("/tmp/idt/ud"); unlink("/tmp/idt/ul"); unlink("/home/idt/u");
        fflush(stdout);
        _exit(0);
    }
    waitpid(p, &st, 0);
    ids("parent");
    unlink("a"); unlink("b"); unlink("/home/idt/a"); rmdir("/tmp/idt"); rmdir("/home/idt");
    return 0;
}
EOC
cat > "$work/uid.S" <<'EOC'
.global _start
.section .text
_start:
    mov x8, #174
    svc #0
    mov x1, x0
    mov x2, #10
    mov x3, #0
    sub sp, sp, #32
convert:
    udiv x4, x1, x2
    msub x5, x4, x2, x1
    add x5, x5, #'0'
    strb w5, [sp, x3]
    mov x1, x4
    add x3, x3, #1
    cbnz x1, convert
    mov x4, #0
    sub x5, x3, #1
reverse:
    cmp x4, x5
    b.ge print
    ldrb w6, [sp, x4]
    ldrb w7, [sp, x5]
    strb w7, [sp, x4]
    strb w6, [sp, x5]
    add x4, x4, #1
    sub x5, x5, #1
    b reverse
print:
    mov x0, #1
    mov x1, sp
    mov x2, x3
    mov x8, #64
    svc #0
    mov x0, #1
    adr x1, newline
    mov x2, #1
    mov x8, #64
    svc #0
    mov x0, #0
    mov x8, #93
    svc #0
.section .rodata
newline:
    .ascii "\n"
EOC
idroot=$work/idroot
mkdir -p "$idroot/tmp" "$idroot/etc" "$idroot/home" "$idroot/usr/bin" "$idroot/lib/aarch64-linux-gnu"
cp "$work/root/lib/aarch64-linux-gnu/"* "$idroot/lib/aarch64-linux-gnu/"
echo x > "$idroot/etc/idfile"
as_app=()
if [ "$(id -u)" = 0 ] && command -v setpriv >/dev/null 2>&1; then
  as_app=(setpriv --reuid 10234 --regid 10234 --clear-groups)
  chmod 755 "$work"
fi
want="start 0,0 0,0 0,0,0:0,0,0 0
/etc/idfile 0:0 0:0 0:0
/tmp/idt/a 0:0 0:0 0:0
/home/idt/a 1000:1000 1000:1000 1000:1000
a 1000:1000 1000:1000 1000:1000
. 1000:1000 1000:1000 1000:1000
a 0:0 0:0 0:0
chown 0
/tmp/idt/a 33:34 33:34 33:34
rename 0
b 33:34 33:34 33:34
a 0:0 0:0 0:0
fchown 0
b 0:7 0:7 0:7
b 0:0 0:0 0:0
missing -1 No such file or directory
vfork 0
parent 0,0 0,0 0,0,0:0,0,0 0
setgroups 0 setgid 0 setuid 0
user 1000,1000 1000,1000 1000,1000,1000:1000,1000,1000 1000 27 5
back -1 Operation not permitted
/tmp/idt/u 1000:1000 1000:1000 1000:1000
/tmp/idt/ud 1000:1000 1000:1000 1000:1000
link 1000:1000
/home/idt/u 1000:1000 1000:1000 1000:1000
others -1 Operation not permitted
chgrp 0
/tmp/idt/u 1000:27 1000:27 1000:27
grandchild 1000,1000 1000,1000 1000,1000,1000:1000,1000,1000 1000 27 5
parent 0,0 0,0 0,0,0:0,0,0 0"
ids_static() { # program, CORTEX_IDS=... or nothing
  local p=$1
  shift
  (cd "$work" && "${as_app[@]}" env -i CORTEX_ROOT="$idroot" CORTEX_EXEC_BIN="$idroot/usr/bin/$p" "$@" timeout 60 qemu-aarch64 "$work/libcortex-exec.so" "$p" 2>&1)
}
ids_dynamic() {
  (cd "$work" && "${as_app[@]}" env -i CORTEX_ROOT="$idroot" timeout 60 qemu-aarch64 "$cross/ld-linux-aarch64.so.1" \
    --preload "$work/hook.so" --library-path "$cross" "$idroot/usr/bin/$1" 2>&1 | grep -v "cannot be preloaded")
}
aarch64-linux-gnu-gcc -O2 -w -static -o "$idroot/usr/bin/ids_static" "$work/ids_prog.c" &&
  aarch64-linux-gnu-gcc -O2 -w -o "$idroot/usr/bin/ids_dynamic" "$work/ids_prog.c" &&
  aarch64-linux-gnu-gcc -O2 -w -DRAW -o "$idroot/usr/bin/ids_raw" "$work/ids_prog.c" &&
  aarch64-linux-gnu-gcc -nostdlib -static -o "$idroot/usr/bin/uid" "$work/uid.S" || bad "the id programs did not build"
[ "$(id -u)" = 0 ] && chown -R 10234:10234 "$idroot"
for kind in static dynamic raw; do
  if [ "$kind" = static ]; then out=$(ids_static ids_static); else out=$(ids_dynamic "ids_$kind"); fi
  check "a program ($kind) is root of the rootfs, may become another user, and sees and sets owners (#126)" test "$out" = "$want"
  [ "$out" = "$want" ] || diff <(echo "$want") <(echo "$out") | sed 's/^/        /' | head -20
done
check "a program without a C library is told that it is root (#126)" test "$(ids_static uid)" = 0
check "or the user it was started as" test "$(ids_static uid CORTEX_IDS=1000,1000,1000:1000,1000,1000:1000,27)" = 1000
check "or the app's own, in a shell without the fake root" test "$(ids_static uid CORTEX_IDS=10234,10234,10234:10234,10234,10234)" = 10234

# Android ends a program that makes a call its apps may not make (SIGSYS). In a dynamic program the hook
# handles that signal; a static one never makes the call (#132). What Linux would answer is in the
# comments: the arguments are wrong on purpose. accept() is made as accept4(), and /dev/shm, which
# Android does not have, is the rootfs's.
echo "== calls that Android refuses, in a static program"
cat > "$work/refused.c" <<'EOC'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>
static void say(const char *what, long r) { printf("%s %s\n", what, r < 0 ? strerror(errno) : "ok"); }
int main(void) {
    say("fanotify_init", syscall(SYS_fanotify_init, ~0u, 0)); // EINVAL (root)
    say("swapon", syscall(SYS_swapon, "/none", ~0));          // EINVAL (root)
    say("mq_unlink", syscall(SYS_mq_unlink, "none"));         // ENOENT
    say("shmget", syscall(SYS_shmget, 0, 0, 0));              // EINVAL
    say("keyctl", syscall(SYS_keyctl, ~0, 0, 0));             // EOPNOTSUPP
    struct sockaddr_un a = {AF_UNIX, "/tmp/refused.sock"};
    int s = socket(AF_UNIX, SOCK_STREAM, 0), c = socket(AF_UNIX, SOCK_STREAM, 0);
    unlink(a.sun_path);
    if (bind(s, (void *)&a, sizeof(a)) || listen(s, 1) || connect(c, (void *)&a, sizeof(a)) || write(c, "hi", 2) != 2) say("socket", -1);
    char b[3] = "";
    int r = syscall(SYS_accept, s, NULL, NULL);
    say("accept", r);
    if (r >= 0 && read(r, b, 2) == 2) puts(b);
    struct stat st;
    mkdir("/tmp/shm", 01777);
    say("/dev/shm", open("/dev/shm/refused", O_CREAT | O_RDWR, 0600));
    say("is /tmp/shm", stat("/tmp/shm/refused", &st));
    return 0;
}
EOC
aarch64-linux-gnu-gcc -O2 -w -static -o "$idroot/usr/bin/refused" "$work/refused.c" || bad "refused did not build"
mkdir -p "$idroot/tmp" && chmod 1777 "$idroot/tmp"
want="fanotify_init Operation not permitted
swapon Operation not permitted
mq_unlink Function not implemented
shmget Function not implemented
keyctl Function not implemented
accept ok
hi
/dev/shm ok
is /tmp/shm ok"
out=$(ids_static refused)
check "a static program is told that a call Android refuses is not there (#132)" test "$out" = "$want"
[ "$out" = "$want" ] || diff <(echo "$want") <(echo "$out") | sed 's/^/        /' | head -20
# /dev/shm is made again after "rm -rf /tmp/*", at a dynamic program's first use of it (#134)
cat > "$work/shm_made.c" <<'EOC'
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
int main(void) {
    struct stat st;
    int fd = open("/dev/shm/.made", O_CREAT | O_EXCL | O_RDWR, 0600);
    printf("%s ", fd < 0 ? strerror(errno) : "ok");
    puts(stat("/tmp/shm/.made", &st) == 0 && stat("/dev/shm", &st) == 0 && (st.st_mode & 07777) == 01777 ? "01777" : "no");
    return 0;
}
EOC
aarch64-linux-gnu-gcc -O2 -w -o "$idroot/usr/bin/shm_made" "$work/shm_made.c" || bad "shm_made did not build"
rm -rf "$idroot/tmp/shm"
out=$(ids_dynamic shm_made)
check "/dev/shm is made when it is missing (#134)" test "$out" = "ok 01777"
[ "$out" = "ok 01777" ] || echo "        $out"

echo
echo "$passed passed, $failed failed"
[ "$failed" = 0 ]
