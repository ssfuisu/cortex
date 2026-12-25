#define _GNU_SOURCE
#include <features.h>
// glibc 2.38 has strtol() and sscanf() a second time, for C23's binary numbers, and its headers choose
// those with _GNU_SOURCE. The hook does not need them, and without them it loads into the programs of
// every system from glibc 2.34 on (libcortex-run.so, #124).
#undef __GLIBC_USE_C2X_STRTOL
#define __GLIBC_USE_C2X_STRTOL 0
#undef __GLIBC_USE_C23_STRTOL
#define __GLIBC_USE_C23_STRTOL 0
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdarg.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/sysinfo.h>
#include <dirent.h>
#include <limits.h>
#include <errno.h>
#include <signal.h>
#include <ucontext.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <resolv.h>
#include <utime.h>
#include <sys/time.h>
#include <pwd.h>
#include <grp.h>
#include <shadow.h>
#include <pthread.h>
#include <sys/wait.h>
#include <sys/sendfile.h>
#include <sys/mman.h>
#include <sched.h>
#include <time.h>
#include <sys/xattr.h>
#include <fnmatch.h>
#include <ftw.h>
#include <glob.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/sysmacros.h>
#include <net/if.h>
#include <termios.h>
#include <link.h>
#include <sys/auxv.h>
#include <sys/ptrace.h>
#include <elf.h>

#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE (1 << 1)
#endif

// The code that is added to static Go programs (gosys/gosys.c), built by scripts/build-gosys.sh. A
// build without it works as before, only without Go support. It is AArch64 code: the 32-bit hook
// has none (a 32-bit phone cannot run 64-bit programs).
#if defined(__has_include) && defined(__LP64__)
#if __has_include("gosys/gosys_blob.h")
#include "gosys/gosys_abi.h"
#include "gosys/gosys_blob.h"
#define CORTEX_HAVE_GOSYS 1
#endif
#endif

// The function the hook passes a call on to: the C library's of the same name. On 32-bit ARM, Ubuntu
// builds everything with a 64-bit time_t and off_t, and the headers give this library's functions
// the names of those versions (stat() is __stat64_time64): the one to call is that one. The plain
// name is the old 32-bit version, whose struct stat is laid out otherwise, so a stat() answered
// with nonsense (a size of 53021371269120 for a 12345-byte file).
static void *cortex_next(void *own, const char *name) {
#if !defined(__LP64__)
    Dl_info info;
    if (own && dladdr(own, &info) && info.dli_sname && info.dli_saddr == own) {
        void *next = dlsym(RTLD_NEXT, info.dli_sname);
        if (next) return next;
    }
#endif
    (void)own;
    return dlsym(RTLD_NEXT, name);
}

// The hook is one translation unit split into parts by topic, in this order (later parts use
// the static functions of earlier ones).
#include "traced_start.h"
#include "hook/syscalls.c"
#include "hook/paths.c"
#include "hook/hardlinks.c"
#include "hook/ids.c"
#include "hook/shared_links.c"
#include "hook/signals.c"
#include "hook/setup.c"
#include "hook/openat2_walk.c"
#include "hook/files.c"
#include "hook/fileops.c"
#include "hook/identity.c"
#include "hook/privileged.c"
#include "hook/compression.c"
#include "hook/env.c"
#include "hook/exec_probe.c"
#include "hook/static_programs.c"
#include "hook/go_programs.c"
#include "hook/exec.c"
#include "hook/bun_syscalls.c"
#include "hook/net.c"
#include "hook/sockets.c"
#include "hook/ifaddrs.c"
#include "hook/sysv_shm.c"
#include "hook/posix_shm.c"
#include "hook/memfd_locks.c"
#include "hook/termios.c"
#include "hook/debuggers.c"
