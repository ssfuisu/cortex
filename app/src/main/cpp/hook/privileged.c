// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Calls an app may not make (chown, mknod, capabilities, prctl, landlock, seccomp, namespaces,
// close_range) and the generic syscall() entry point.

// The ARM translator of x86 devices and emulators (ndk_translation, houdini) keeps memory files of
// its own open in the process (ndk_translation at descriptor 3) and needs them whenever it
// translates more code: a program that closes every descriptor it did not open (sshd at start,
// closefrom(3)) made it abort later ("CHECK failed" in mmap_posix.cc). Its memory files open when
// the hook starts survive close(), close_range() and closefrom(); phones that run ARM code
// themselves have none.
#define CORTEX_MAX_KEPT_FDS 4
static int g_kept_fds[CORTEX_MAX_KEPT_FDS]; // ascending
static int g_kept_fd_count = 0;

static int is_kept_fd(int fd) {
    for (int i = 0; i < g_kept_fd_count; i++) {
        if (g_kept_fds[i] == fd) return 1;
    }
    return 0;
}

// Calls fn for each part of [first, last] that leaves out the descriptors in kept (ascending);
// the first nonzero answer of fn is returned, else 0.
static int for_each_range_without(unsigned int first, unsigned int last, const int *kept, int nkept,
                                  int (*fn)(unsigned int, unsigned int, void *), void *arg) {
    unsigned int from = first;
    for (int i = 0; i < nkept && from <= last; i++) {
        if (kept[i] < 0 || (unsigned int)kept[i] < from || (unsigned int)kept[i] > last) continue;
        unsigned int k = (unsigned int)kept[i];
        if (k > from) {
            int r = fn(from, k - 1, arg);
            if (r != 0) return r;
        }
        if (k == last) return 0;
        from = k + 1;
    }
    return from <= last ? fn(from, last, arg) : 0;
}

#ifndef CORTEX_HOST_TEST

// ndk_translation's file is "/memfd:child"; any memory file counts in a process whose executable is
// a translator's runner (houdini). ndk_translation shows a program its own path as /proc/self/exe,
// so the name is what tells there.
//
// This runs at the start of every program, so it costs three system calls on a phone that runs ARM
// code itself: the descriptors that are open (/proc/self/fd, read at once) are all that are asked
// about, where asking about each of the numbers from 3 to 63 was 61 readlink() calls in every
// process that was started.
// Set once this process knows that it has none (it looked, or was told by CORTEX_NT=0 in its
// environment, which prepare_cortex_env hands on to the programs it starts)
static int g_no_translator = 0;

__attribute__((constructor(102))) static void find_translator_files(void) {
    // The first program of a session looks; the ones it starts are told (a translator is there for
    // all the programs of a machine or for none, and where it is not known they look as before)
    const char *known = cortex_libc_getenv("CORTEX_NT");
    if (known && known[0] == '0' && known[1] == '\0') {
        g_no_translator = 1;
        return;
    }
    ssize_t (*real_readlink)(const char *, char *, size_t) = (ssize_t (*)(const char *, char *, size_t))dlsym(RTLD_NEXT, "readlink");
    int (*real_open)(const char *, int, ...) = (int (*)(const char *, int, ...))cortex_next((void *)open, "open");
    int (*real_close)(int) = (int (*)(int))dlsym(RTLD_NEXT, "close");
    ssize_t (*real_getdents64)(int, void *, size_t) = (ssize_t (*)(int, void *, size_t))dlsym(RTLD_NEXT, "getdents64");
    if (!real_readlink || !real_open || !real_close) return;
    int dir = real_getdents64 ? real_open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
    if (dir < 0) return;
    // The numbers of the descriptors open now, those from 3 to 63 (the directory's own left out)
    char entries[2048];
    unsigned char open_fds[64];
    int nopen = 0;
    for (;;) {
        long n = real_getdents64(dir, entries, sizeof(entries));
        if (n <= 0) break;
        for (long off = 0; off < n;) {
            // struct linux_dirent64: d_ino (8), d_off (8), d_reclen (2), d_type (1), then d_name
            unsigned short reclen;
            memcpy(&reclen, entries + off + 16, sizeof(reclen));
            const char *name = entries + off + 19;
            off += reclen ? reclen : n; // a record without a length ends the buffer
            if (name[0] < '0' || name[0] > '9') continue; // "." and ".."
            int fd = atoi(name);
            if (fd >= 3 && fd < 64 && fd != dir) open_fds[nopen++] = (unsigned char)fd;
        }
        // A short answer is the whole directory; asking again would only be told "no more"
        if ((size_t)n + 64 <= sizeof(entries)) break;
    }
    real_close(dir);
    if (nopen == 0) {
        g_no_translator = 1;
        return;
    }

    char path[PATH_MAX];
    int runner = 0;
    ssize_t n = real_readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n > 0) {
        path[n] = '\0';
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        runner = strncmp(base, "ndk_translation", 15) == 0 || strncmp(base, "houdini", 7) == 0;
    }
    // In ascending order, as the list is kept
    for (int i = 0; i < nopen - 1; i++) {
        for (int j = i + 1; j < nopen; j++) {
            if (open_fds[j] < open_fds[i]) {
                unsigned char t = open_fds[i];
                open_fds[i] = open_fds[j];
                open_fds[j] = t;
            }
        }
    }
    for (int i = 0; i < nopen && g_kept_fd_count < CORTEX_MAX_KEPT_FDS; i++) {
        char link[32], target[64];
        snprintf(link, sizeof(link), "/proc/self/fd/%d", open_fds[i]);
        ssize_t m = real_readlink(link, target, sizeof(target) - 1);
        if (m <= 0) continue;
        target[m] = '\0';
        if (strncmp(target, "/memfd:child", 12) == 0 || (runner && strncmp(target, "/memfd:", 7) == 0)) {
            g_kept_fds[g_kept_fd_count++] = open_fds[i];
        }
    }
    if (g_kept_fd_count == 0) g_no_translator = 1;
}

// The owner is recorded for the programs to see (ids.c): the kernel lets the app give its files to
// no other user
int chown(const char *pathname, uid_t owner, gid_t group) {
    char buf[PATH_MAX];
    const char *target = pathname ? rewrite_path(pathname, buf, sizeof(buf)) : NULL;
    if (!target) {
        errno = EFAULT;
        return -1;
    }
    return fake_chown(AT_FDCWD, target, owner, group, 0);
}
int fchown(int fd, uid_t owner, gid_t group) { return fake_chown(fd, NULL, owner, group, 0); }
int lchown(const char *pathname, uid_t owner, gid_t group) {
    char buf[PATH_MAX];
    const char *target = pathname ? rewrite_path(pathname, buf, sizeof(buf)) : NULL;
    if (!target) {
        errno = EFAULT;
        return -1;
    }
    return fake_chown(AT_FDCWD, target, owner, group, AT_SYMLINK_NOFOLLOW);
}
int fchownat(int dirfd, const char *pathname, uid_t owner, gid_t group, int flags) {
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    if (!target) {
        errno = EFAULT;
        return -1;
    }
    if (target[0] == '\0' && (flags & AT_EMPTY_PATH)) return fake_chown(dirfd, NULL, owner, group, 0);
    return fake_chown(dirfd, target, owner, group, flags & AT_SYMLINK_NOFOLLOW);
}
int chroot(const char *path) { (void)path; return 0; }

// Hook mkfifo / mkfifoat / mknod / mknodat
int mkfifo(const char *pathname, mode_t mode);
int mkfifoat(int dirfd, const char *pathname, mode_t mode);

int mknodat(int dirfd, const char *pathname, mode_t mode, dev_t dev) {
    (void)dev;
    if (!pathname) {
        errno = EFAULT;
        return -1;
    }
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    // A file type of 0 means a regular file, as in mknod(2), which also fails with EEXIST instead
    // of touching an existing file.
    if (S_ISREG(mode) || (mode & S_IFMT) == 0) {
        // mknod(2) returns 0 on success, never a file descriptor: close the
        // transient fd instead of leaking one per call (tar/dpkg extract
        // thousands of files; leaked fds exhaust the table -> EBADF noise).
        int fd = openat(dirfd, target, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, mode & 07777);
        if (fd >= 0) {
            close(fd);
            return 0;
        }
        return -1;
    }
    if (S_ISFIFO(mode)) {
        return mkfifoat(dirfd, target, mode);
    }
    return 0;
}

int mknod(const char *pathname, mode_t mode, dev_t dev) {
    return mknodat(AT_FDCWD, pathname, mode, dev);
}

int mkfifoat(int dirfd, const char *pathname, mode_t mode) {
    static int (*orig_mkfifoat)(int, const char *, mode_t) = NULL;
    if (!orig_mkfifoat) orig_mkfifoat = (int (*)(int, const char *, mode_t))dlsym(RTLD_NEXT, "mkfifoat");
    if (!pathname) {
        errno = EFAULT;
        return -1;
    }
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    if (orig_mkfifoat) {
        return orig_mkfifoat(dirfd, target, mode);
    }
    static int (*orig_mkfifo)(const char *, mode_t) = NULL;
    if (!orig_mkfifo) orig_mkfifo = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "mkfifo");
    if (orig_mkfifo && dirfd == AT_FDCWD) {
        return orig_mkfifo(target, mode);
    }
    return -1;
}

int mkfifo(const char *pathname, mode_t mode) {
    return mkfifoat(AT_FDCWD, pathname, mode);
}

// Hook sync / syncfs to prevent Android flash storage stalls during dpkg operations
void sync(void) {
    // No-op
}

int syncfs(int fd) {
    (void)fd;
    return 0;
}

static int cortex_capget(void *hdrp, void *datap) {
    static int (*orig_capget)(void *, void *) = NULL;
    if (!orig_capget) orig_capget = (int (*)(void *, void *))dlsym(RTLD_NEXT, "capget");
    if (orig_capget && orig_capget(hdrp, datap) == 0) {
        return 0;
    }
    if (datap) {
        uint32_t ver = hdrp ? *(const uint32_t *)hdrp : 0;
        size_t nbytes = (ver == 0x20071026U || ver == 0x20080522U) ? 24 : 12;
        memset(datap, 0, nbytes);
    }
    errno = 0;
    return 0;
}

int capget(void *hdrp, void *datap) {
    return CORTEX_KEEP_ERRNO(cortex_capget(hdrp, datap));
}
int capset(void *hdrp, const void *datap) { (void)hdrp; (void)datap; return 0; }

int prctl(int option, ...) {
    va_list ap;
    va_start(ap, option);
    unsigned long arg2 = va_arg(ap, unsigned long);
    unsigned long arg3 = va_arg(ap, unsigned long);
    unsigned long arg4 = va_arg(ap, unsigned long);
    unsigned long arg5 = va_arg(ap, unsigned long);
    va_end(ap);

    // PR_SET_NO_NEW_PRIVS = 38, PR_GET_NO_NEW_PRIVS = 39
#ifdef PR_SET_NO_NEW_PRIVS
    if (option == PR_SET_NO_NEW_PRIVS) return 0;
#endif
    if (option == 38) return 0;
#ifdef PR_GET_NO_NEW_PRIVS
    if (option == PR_GET_NO_NEW_PRIVS) return 1;
#endif
    if (option == 39) return 1;

    // PR_SET_SECCOMP = 22, PR_GET_SECCOMP = 21
#ifdef PR_SET_SECCOMP
    if (option == PR_SET_SECCOMP) { errno = EINVAL; return -1; }
#endif
    if (option == 22) { errno = EINVAL; return -1; }
#ifdef PR_GET_SECCOMP
    if (option == PR_GET_SECCOMP) return 0;
#endif
    if (option == 21) return 0;

    // PR_SET_SPECULATION_CTRL = 47
    if (option == 47) return 0;

    static int (*orig_prctl)(int, unsigned long, unsigned long, unsigned long, unsigned long) = NULL;
    if (!orig_prctl) orig_prctl = (int (*)(int, unsigned long, unsigned long, unsigned long, unsigned long))cortex_next((void *)prctl, "prctl");
    return orig_prctl ? orig_prctl(option, arg2, arg3, arg4, arg5) : 0;
}

// Limits that leave a process no new descriptors (RLIMIT_NOFILE below 16) or no file writes
// (RLIMIT_FSIZE 0) are not applied. Sandboxes give them to their unprivileged part (sshd's before
// login sets 1 and 0, with the seccomp filter above), and Android's ARM translator (emulators, x86
// devices) needs new descriptors and memory files in the process: sshd's died in it ("CHECK failed"
// in its mmap) and the client's connection was reset. Other limits are set as asked.
static int sandbox_only_limit(int resource, const struct rlimit *rlim) {
    if (!rlim) return 0;
    if (resource == RLIMIT_NOFILE) return rlim->rlim_cur < 16;
    if (resource == RLIMIT_FSIZE) return rlim->rlim_cur == 0;
    return 0;
}

int setrlimit(__rlimit_resource_t resource, const struct rlimit *rlim) {
    if (sandbox_only_limit((int)resource, rlim)) return 0;
    static int (*orig_setrlimit)(__rlimit_resource_t, const struct rlimit *) = NULL;
#if defined(__USE_FILE_OFFSET64) && !defined(__LP64__)
    // With 64-bit file offsets on a 32-bit system this function is setrlimit64
    if (!orig_setrlimit) orig_setrlimit = (int (*)(__rlimit_resource_t, const struct rlimit *))dlsym(RTLD_NEXT, "setrlimit64");
#else
    if (!orig_setrlimit) orig_setrlimit = (int (*)(__rlimit_resource_t, const struct rlimit *))cortex_next((void *)setrlimit, "setrlimit");
#endif
    if (!orig_setrlimit) {
        errno = ENOSYS;
        return -1;
    }
    return orig_setrlimit(resource, rlim);
}
#if defined(__LP64__)
__asm__(".globl setrlimit64\n" ".set setrlimit64, setrlimit\n");
#endif

#ifndef LANDLOCK_CREATE_RULESET_VERSION
#define LANDLOCK_CREATE_RULESET_VERSION (1U << 0)
#endif

#ifndef __NR_landlock_create_ruleset
#define __NR_landlock_create_ruleset 444
#endif
#ifndef __NR_landlock_add_rule
#define __NR_landlock_add_rule 445
#endif
#ifndef __NR_landlock_restrict_self
#define __NR_landlock_restrict_self 446
#endif

#ifndef __NR_seccomp
#if defined(__aarch64__)
#define __NR_seccomp 277
#elif defined(__x86_64__)
#define __NR_seccomp 317
#elif defined(__arm__)
#define __NR_seccomp 383
#else
#define __NR_seccomp 277
#endif
#endif

#ifndef __NR_unshare
#if defined(__aarch64__)
#define __NR_unshare 97
#elif defined(__x86_64__)
#define __NR_unshare 272
#elif defined(__arm__)
#define __NR_unshare 337
#else
#define __NR_unshare 97
#endif
#endif

#ifndef __NR_setns
#if defined(__aarch64__)
#define __NR_setns 268
#elif defined(__x86_64__)
#define __NR_setns 308
#elif defined(__arm__)
#define __NR_setns 375
#else
#define __NR_setns 268
#endif
#endif

#ifndef __NR_clone3
#define __NR_clone3 435
#endif
#ifndef __NR_pidfd_open
#define __NR_pidfd_open 434
#endif
#ifndef __NR_pidfd_send_signal
#define __NR_pidfd_send_signal 424
#endif
#ifndef __NR_pidfd_getfd
#define __NR_pidfd_getfd 438
#endif
#ifndef __NR_close_range
#define __NR_close_range 436
#endif
#ifndef __NR_faccessat
#if defined(__aarch64__)
#define __NR_faccessat 48
#elif defined(__arm__)
#define __NR_faccessat 334
#elif defined(__x86_64__)
#define __NR_faccessat 269
#endif
#endif
#ifndef __NR_faccessat2
#define __NR_faccessat2 439
#endif
#ifndef __NR_statx
#if defined(__aarch64__) || defined(__arm__)
#define __NR_statx 291
#elif defined(__x86_64__)
#define __NR_statx 332
#endif
#endif

#ifndef SECCOMP_SET_MODE_STRICT
#define SECCOMP_SET_MODE_STRICT 0
#endif
#ifndef SECCOMP_SET_MODE_FILTER
#define SECCOMP_SET_MODE_FILTER 1
#endif
#ifndef SECCOMP_GET_ACTION_AVAIL
#define SECCOMP_GET_ACTION_AVAIL 2
#endif

int landlock_create_ruleset(const void *attr, size_t size, uint32_t flags) {
    (void)attr;
    (void)size;
    (void)flags;
    errno = ENOSYS;
    return -1;
}

int landlock_add_rule(int ruleset_fd, int rule_type, const void *rule_attr, uint32_t flags) {
    (void)ruleset_fd;
    (void)rule_type;
    (void)rule_attr;
    (void)flags;
    errno = ENOSYS;
    return -1;
}

int landlock_restrict_self(int ruleset_fd, uint32_t flags) {
    (void)ruleset_fd;
    (void)flags;
    errno = ENOSYS;
    return -1;
}

int seccomp(unsigned int operation, unsigned int flags, void *args) {
    (void)flags;
    (void)args;
    if (operation != SECCOMP_SET_MODE_STRICT &&
        operation != SECCOMP_SET_MODE_FILTER &&
        operation != SECCOMP_GET_ACTION_AVAIL &&
        operation != 3 /* SECCOMP_GET_NOTIF_SIZES */) {
        errno = EINVAL;
        return -1;
    }
    errno = ENOSYS;
    return -1;
}

int unshare(int flags) {
    (void)flags;
    errno = ENOSYS;
    return -1;
}

int setns(int fd, int nstype) {
    (void)fd;
    (void)nstype;
    errno = ENOSYS;
    return -1;
}

#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC (1U << 2)
#endif

static int close_range_all(unsigned int first, unsigned int last, int flags);

static int close_range_part(unsigned int first, unsigned int last, void *flags) {
    return close_range_all(first, last, *(int *)flags);
}

static void memfd_locks_close_range(unsigned int first, unsigned int last); // memfd_locks.c

int close_range(unsigned int first, unsigned int last, int flags) {
    if (!(flags & CLOSE_RANGE_CLOEXEC) && first <= last) memfd_locks_close_range(first, last);
    // Close-on-exec only (CLOSE_RANGE_CLOEXEC) leaves the translator's files open
    if (g_kept_fd_count > 0 && !(flags & CLOSE_RANGE_CLOEXEC)) {
        return for_each_range_without(first, last, g_kept_fds, g_kept_fd_count, close_range_part, &flags);
    }
    return close_range_all(first, last, flags);
}

// glibc's closefrom() makes the close_range system call itself, past the function above
void closefrom(int lowfd) {
    close_range(lowfd < 0 ? 0U : (unsigned int)lowfd, ~0U, 0);
}

// glibc's posix_spawn() executes file_actions inside the vfork child via direct syscalls (bypassing
// close() / close_range() hooks), so filter kept translator descriptors while building the actions
// list (Python 3.14 subprocess.Popen passes POSIX_SPAWN_CLOSEFROM=3 by default).
int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *file_actions, int fd) {
    static int (*orig_addclose)(posix_spawn_file_actions_t *, int) = NULL;
    if (!orig_addclose) {
        orig_addclose = (int (*)(posix_spawn_file_actions_t *, int))dlsym(RTLD_NEXT, "posix_spawn_file_actions_addclose");
    }
    if (g_kept_fd_count > 0 && is_kept_fd(fd)) return 0;
    return orig_addclose ? orig_addclose(file_actions, fd) : ENOSYS;
}

// Whether the close_range system call works here. Android's seccomp filter only lets apps make it
// from Android 12 on; before, it is answered with SIGSYS, which the SIGSYS handler turns into ENOSYS
// in this process. Asked once, with a range where no descriptor is open.
static int close_range_usable(void) {
    static int usable = -1;
    if (usable >= 0) return usable;
#ifdef __NR_close_range
    static long (*raw_syscall)(long, ...) = NULL;
    if (!raw_syscall) raw_syscall = (long (*)(long, ...))dlsym(RTLD_NEXT, "syscall");
    int saved = errno;
    long r = raw_syscall ? raw_syscall(__NR_close_range, 0x7ffffffeU, 0x7ffffffeU, 0) : -1;
    usable = r == 0 ? 1 : 0;
    errno = saved;
#else
    usable = 0;
#endif
    return usable;
}

// The descriptors from `from` up that are open now, each as a close action of its own: what a
// closefrom action does, without the close_range system call
static int add_close_actions_for_open_fds(posix_spawn_file_actions_t *file_actions, int from) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return errno ? errno : ENOMEM;
    int self = dirfd(d);
    int rc = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        long fd = strtol(e->d_name, NULL, 10);
        if (fd < from || fd == self || fd > INT_MAX) continue;
        rc = posix_spawn_file_actions_addclose(file_actions, (int)fd);
        if (rc != 0) break;
    }
    closedir(d);
    return rc;
}

int posix_spawn_file_actions_addclosefrom_np(posix_spawn_file_actions_t *file_actions, int from) {
    static int (*orig_addclosefrom)(posix_spawn_file_actions_t *, int) = NULL;
    if (!orig_addclosefrom) {
        orig_addclosefrom = (int (*)(posix_spawn_file_actions_t *, int))dlsym(RTLD_NEXT, "posix_spawn_file_actions_addclosefrom_np");
    }
    if (!orig_addclosefrom) return ENOSYS;
    // glibc's spawn child carries out a closefrom action with the close_range system call, after it
    // has set every signal handler back to the default, the SIGSYS one included: where Android's
    // filter refuses it (before Android 12), the child died of SIGSYS ("Bad system call"). Python
    // 3.13 and newer start every subprocess so (py3compile, so installing python3-minimal failed).
    if (from >= 0 && !close_range_usable()) return add_close_actions_for_open_fds(file_actions, from);
    if (from < 0 || g_kept_fd_count == 0) return orig_addclosefrom(file_actions, from);

    int cur = from;
    for (int i = 0; i < g_kept_fd_count; i++) {
        int k = g_kept_fds[i];
        if (k < cur) continue;
        for (int fd = cur; fd < k; fd++) {
            int r = posix_spawn_file_actions_addclose(file_actions, fd);
            if (r != 0) return r;
        }
        cur = k + 1;
    }
    return orig_addclosefrom(file_actions, cur);
}

// ---- Paths in the file actions of posix_spawn() ----------------------------------------------
// The child of glibc's posix_spawn() opens files and changes its directory with system calls of its own,
// past open() and chdir() above: their paths are mapped when the action is added. libuv does so for a
// program that is started in a directory (1.53 and newer), and Rust's standard library: Neovim's plugin and
// language server installations failed with ENOENT (#130).

// One action as glibc keeps it (posix/spawn_int.h). The two that matter here have had their numbers since
// glibc 2.29; spawn_actions_known() looks whether this C library does the same before anything is read.
struct spawn_action {
    int tag;
    union {
        struct {
            int fd;
            char *path;
            int oflag;
            mode_t mode;
        } open;
        struct {
            int fd;
            int newfd;
        } dup2;
        char *chdir_path;
        int fchdir_fd;
    } u;
};
enum { SPAWN_ACTION_DUP2 = 1, SPAWN_ACTION_OPEN = 2, SPAWN_ACTION_CHDIR = 3, SPAWN_ACTION_FCHDIR = 4 };

typedef int (*spawn_addpath_f_type)(posix_spawn_file_actions_t *, const char *);
typedef int (*spawn_addfd_f_type)(posix_spawn_file_actions_t *, int);

static spawn_addpath_f_type real_addchdir(void) {
    static spawn_addpath_f_type orig = NULL;
    if (!orig) orig = (spawn_addpath_f_type)dlsym(RTLD_NEXT, "posix_spawn_file_actions_addchdir_np");
    if (!orig) orig = (spawn_addpath_f_type)dlsym(RTLD_NEXT, "posix_spawn_file_actions_addchdir");
    return orig;
}

static int spawn_actions_known(void) {
    static int known = -1;
    int k = __atomic_load_n(&known, __ATOMIC_RELAXED);
    if (k >= 0) return k;
    k = 0;
    spawn_addpath_f_type add_chdir = real_addchdir();
    spawn_addfd_f_type add_fchdir = (spawn_addfd_f_type)dlsym(RTLD_NEXT, "posix_spawn_file_actions_addfchdir_np");
    posix_spawn_file_actions_t fa;
    if (add_chdir && add_fchdir && posix_spawn_file_actions_init(&fa) == 0) {
        if (add_fchdir(&fa, 7) == 0 && add_chdir(&fa, "/x") == 0 && fa.__used == 2) {
            const struct spawn_action *a = (const struct spawn_action *)fa.__actions;
            k = a[0].tag == SPAWN_ACTION_FCHDIR && a[0].u.fchdir_fd == 7 &&
                a[1].tag == SPAWN_ACTION_CHDIR && strcmp(a[1].u.chdir_path, "/x") == 0;
        }
        posix_spawn_file_actions_destroy(&fa);
    }
    __atomic_store_n(&known, k, __ATOMIC_RELAXED);
    return k;
}

// Whether an action changes the child's directory
static int spawn_actions_change_dir(const posix_spawn_file_actions_t *file_actions) {
    if (!file_actions || file_actions->__used <= 0 || !spawn_actions_known()) return 0;
    const struct spawn_action *a = (const struct spawn_action *)file_actions->__actions;
    for (int i = 0; i < file_actions->__used; i++) {
        if (a[i].tag == SPAWN_ACTION_CHDIR || a[i].tag == SPAWN_ACTION_FCHDIR) return 1;
    }
    return 0;
}

// Puts dir/path (path alone when it is absolute) in dir
static int spawn_dir_enter(char *dir, size_t size, const char *path) {
    size_t len = path[0] == '/' ? 0 : strlen(dir);
    size_t add = strlen(path);
    if (len + add + 2 > size) return 0;
    if (len > 0 && dir[len - 1] != '/') dir[len++] = '/';
    memcpy(dir + len, path, add + 1);
    return 1;
}

// The directory the actions leave the child in, in which it looks for a relative program path: 1 with a path
// in dir, 0 when they do not change it (or it cannot be told)
static int spawn_actions_dir(const posix_spawn_file_actions_t *file_actions, char *dir, size_t size) {
    if (!spawn_actions_change_dir(file_actions)) return 0;
    static char *(*orig_getcwd)(char *, size_t) = NULL;
    if (!orig_getcwd) orig_getcwd = (char *(*)(char *, size_t))dlsym(RTLD_NEXT, "getcwd");
    if (!orig_getcwd || !orig_getcwd(dir, size)) return 0;
    const struct spawn_action *a = (const struct spawn_action *)file_actions->__actions;
    for (int i = 0; i < file_actions->__used; i++) {
        if (a[i].tag == SPAWN_ACTION_CHDIR) {
            if (!spawn_dir_enter(dir, size, a[i].u.chdir_path)) return 0;
        } else if (a[i].tag == SPAWN_ACTION_FCHDIR) {
            // The descriptor may be one that the actions before made
            int fd = a[i].u.fchdir_fd;
            const char *opened = NULL;
            for (int k = i - 1; k >= 0 && !opened; k--) {
                if (a[k].tag == SPAWN_ACTION_DUP2 && a[k].u.dup2.newfd == fd) fd = a[k].u.dup2.fd;
                else if (a[k].tag == SPAWN_ACTION_OPEN && a[k].u.open.fd == fd) opened = a[k].u.open.path;
            }
            char link[48];
            if (!opened) {
                snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
                ssize_t n = cortex_libc_syscall(SYS_readlinkat, AT_FDCWD, link, dir, size - 1);
                if (n <= 0 || (size_t)n >= size - 1 || dir[0] != '/') return 0;
                dir[n] = '\0';
            } else if (!spawn_dir_enter(dir, size, opened)) {
                return 0;
            }
        }
    }
    return 1;
}

// The path for an action that is added after those of file_actions. A relative path is the kernel's to follow
// in the child when an action before it changes the directory.
static const char *spawn_action_path(const posix_spawn_file_actions_t *file_actions, const char *path, char *buf, size_t size) {
    init_cortex_hook();
    if (path[0] != '/' && spawn_actions_change_dir(file_actions)) return path;
    return rewrite_path(path, buf, size);
}

int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *__restrict file_actions, int fd,
                                     const char *__restrict path, int oflag, mode_t mode) {
    static int (*orig_addopen)(posix_spawn_file_actions_t *, int, const char *, int, mode_t) = NULL;
    if (!orig_addopen) {
        orig_addopen = (int (*)(posix_spawn_file_actions_t *, int, const char *, int, mode_t))dlsym(RTLD_NEXT, "posix_spawn_file_actions_addopen");
    }
    if (!orig_addopen) return ENOSYS;
    char buf[PATH_MAX];
    const char *target = spawn_action_path(file_actions, path, buf, sizeof(buf));
    if (target[0] == '/' || !spawn_actions_change_dir(file_actions)) {
        int nofollow = oflag & O_NOFOLLOW;
        target = (oflag & O_ACCMODE) == O_RDONLY && !(oflag & O_TRUNC) ? hl_to_read(AT_FDCWD, target, nofollow, buf)
                                                                    : hl_before_change(AT_FDCWD, target, nofollow, buf);
    }
    return orig_addopen(file_actions, fd, target, oflag, mode);
}

int posix_spawn_file_actions_addchdir_np(posix_spawn_file_actions_t *__restrict file_actions, const char *__restrict path) {
    spawn_addpath_f_type orig = real_addchdir();
    if (!orig) return ENOSYS;
    char buf[PATH_MAX];
    return orig(file_actions, spawn_action_path(file_actions, path, buf, sizeof(buf)));
}

// The name POSIX.1-2024 gave it, which libuv asks dlsym() for first
int posix_spawn_file_actions_addchdir(posix_spawn_file_actions_t *__restrict file_actions, const char *__restrict path) {
    return posix_spawn_file_actions_addchdir_np(file_actions, path);
}

static int close_range_all(unsigned int first, unsigned int last, int flags) {
    static int (*orig_close_range)(unsigned int, unsigned int, int) = NULL;
    if (!orig_close_range) {
        orig_close_range = (int (*)(unsigned int, unsigned int, int))dlsym(RTLD_NEXT, "close_range");
    }
#ifdef __NR_close_range
    static long (*orig_raw_syscall)(long, ...) = NULL;
    if (!orig_raw_syscall) orig_raw_syscall = (long (*)(long, ...))dlsym(RTLD_NEXT, "syscall");
    if (orig_raw_syscall) {
        long sret = orig_raw_syscall(__NR_close_range, first, last, flags);
        if (sret == 0) return 0;
        if (sret < 0 && errno != ENOSYS) return -1;
    }
#endif
    if (orig_close_range) {
        int cret = orig_close_range(first, last, flags);
        if (cret == 0) return 0;
        if (cret < 0 && errno != ENOSYS) return -1;
    }

    int set_cloexec = (flags & CLOSE_RANGE_CLOEXEC) != 0;

    DIR *d = opendir("/proc/self/fd");
    if (d) {
        int dfd = dirfd(d);
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            int fd = atoi(de->d_name);
            if (fd >= (int)first && (last == ~0U || (unsigned int)fd <= last) && fd != dfd) {
                if (set_cloexec) {
                    int fl = fcntl(fd, F_GETFD);
                    if (fl >= 0) {
                        fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
                    }
                } else {
                    close(fd);
                }
            }
        }
        closedir(d);
        return 0;
    }
    int max_fd = (int)sysconf(_SC_OPEN_MAX);
    if (max_fd <= 0 || max_fd > 1024) max_fd = 1024;
    int end = (last < (unsigned int)max_fd) ? (int)last : max_fd;
    for (int fd = (int)first; fd <= end; fd++) {
        if (set_cloexec) {
            int fl = fcntl(fd, F_GETFD);
            if (fl >= 0) {
                fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
            }
        } else {
            close(fd);
        }
    }
    return 0;
}

// Which arguments of syscall(number, ...) are paths (1: the first, 2: the second, 4: the third, 8: the
// fourth). What syscall() handles above (statx, readlinkat, linkat, mknodat...) is not here, nor is
// what a link points to.
static unsigned syscall_path_args(long number) {
    // with a directory first: the second argument
#define SYSCALL_DIRFD_PATH(nr) \
    if (number == (nr)) return 2u;
    // without: the first
#define SYSCALL_PATH(nr) \
    if (number == (nr)) return 1u;
#ifdef __NR_openat
    SYSCALL_DIRFD_PATH(__NR_openat)
#endif
#ifdef __NR_unlinkat
    SYSCALL_DIRFD_PATH(__NR_unlinkat)
#endif
#ifdef __NR_mkdirat
    SYSCALL_DIRFD_PATH(__NR_mkdirat)
#endif
#ifdef __NR_fchownat
    SYSCALL_DIRFD_PATH(__NR_fchownat)
#endif
#ifdef __NR_fchmodat
    SYSCALL_DIRFD_PATH(__NR_fchmodat)
#endif
#ifdef __NR_utimensat
    SYSCALL_DIRFD_PATH(__NR_utimensat)
#endif
#ifdef __NR_newfstatat
    SYSCALL_DIRFD_PATH(__NR_newfstatat)
#endif
#ifdef __NR_fstatat64
    SYSCALL_DIRFD_PATH(__NR_fstatat64)
#endif
#ifdef __NR_symlinkat
    if (number == __NR_symlinkat) return 4u;
#endif
#ifdef __NR_renameat
    if (number == __NR_renameat) return 2u | 8u;
#endif
#ifdef __NR_renameat2
    if (number == __NR_renameat2) return 2u | 8u;
#endif
#ifdef __NR_open
    SYSCALL_PATH(__NR_open)
#endif
#ifdef __NR_creat
    SYSCALL_PATH(__NR_creat)
#endif
#ifdef __NR_unlink
    SYSCALL_PATH(__NR_unlink)
#endif
#ifdef __NR_rmdir
    SYSCALL_PATH(__NR_rmdir)
#endif
#ifdef __NR_mkdir
    SYSCALL_PATH(__NR_mkdir)
#endif
#ifdef __NR_chmod
    SYSCALL_PATH(__NR_chmod)
#endif
#ifdef __NR_chown32
    SYSCALL_PATH(__NR_chown32)
#endif
#ifdef __NR_lchown32
    SYSCALL_PATH(__NR_lchown32)
#endif
#ifdef __NR_access
    SYSCALL_PATH(__NR_access)
#endif
#ifdef __NR_truncate
    SYSCALL_PATH(__NR_truncate)
#endif
#ifdef __NR_truncate64
    SYSCALL_PATH(__NR_truncate64)
#endif
#ifdef __NR_stat64
    SYSCALL_PATH(__NR_stat64)
#endif
#ifdef __NR_lstat64
    SYSCALL_PATH(__NR_lstat64)
#endif
#ifdef __NR_rename
    if (number == __NR_rename) return 1u | 2u;
#endif
#ifdef __NR_symlink
    if (number == __NR_symlink) return 2u;
#endif
#undef SYSCALL_DIRFD_PATH
#undef SYSCALL_PATH
    return 0;
}

static long syscall_map_path(unsigned long arg, char *buf, size_t bufsz) {
    const char *p = (const char *)arg;
    if (!p || p[0] != '/') return (long)arg; // relative: the working directory is the real one already
    return (long)rewrite_path_in_root(p, buf, bufsz);
}

// A call that names a file while there are emulated hard links (shared_links.c)
static __attribute__((noinline)) long syscall_with_links(long number, long *a) {
    char buf[PATH_MAX];
    long r;
    if (hl_raw_before(number, a, buf, &r)) {
        if (r < 0) errno = (int)-r;
        return r < 0 ? -1 : r;
    }
    dev_t dev = 0;
    ino_t ino = 0;
    const int gone = hl_raw_gone(number, a, &dev, &ino);
    r = call_orig_syscall(number, (unsigned long)a[0], (unsigned long)a[1], (unsigned long)a[2], (unsigned long)a[3], (unsigned long)a[4], (unsigned long)a[5]);
    if (r == 0 && gone) unregister_emulated_hardlink(dev, ino);
    return hl_raw_after(number, a, r);
}

long syscall(long number, ...) {
    va_list ap;
    va_start(ap, number);
    unsigned long arg1 = va_arg(ap, unsigned long);
    unsigned long arg2 = va_arg(ap, unsigned long);
    unsigned long arg3 = va_arg(ap, unsigned long);
    unsigned long arg4 = va_arg(ap, unsigned long);
    unsigned long arg5 = va_arg(ap, unsigned long);
    unsigned long arg6 = va_arg(ap, unsigned long);
    va_end(ap);

#if defined(__NR_readlinkat)
    if (number == __NR_readlinkat) {
        return (long)readlinkat((int)arg1, (const char *)arg2, (char *)arg3, (size_t)arg4);
    }
#endif
#if defined(__NR_readlink)
    if (number == __NR_readlink) {
        return (long)readlink((const char *)arg1, (char *)arg2, (size_t)arg3);
    }
#endif
#if defined(__NR_linkat)
    if (number == __NR_linkat) {
        return (long)linkat((int)arg1, (const char *)arg2, (int)arg3, (const char *)arg4, (int)arg5);
    }
#endif
#if defined(__NR_link)
    if (number == __NR_link) {
        return (long)link((const char *)arg1, (const char *)arg2);
    }
#endif

    // Starting a program: as execve() does, not the kernel's (which finds Android's /bin, may not start
    // a file of the app's storage, and takes /proc/self/exe for Cortex's runner)
    if (number == SYS_execve) {
        return (long)execve((const char *)arg1, (char *const *)arg2, (char *const *)arg3);
    }
#ifdef SYS_execveat
    if (number == SYS_execveat) {
        return (long)execveat((int)arg1, (const char *)arg2, (char *const *)arg3, (char *const *)arg4, (int)arg5);
    }
#endif

#ifdef __NR_landlock_create_ruleset
    if (number == __NR_landlock_create_ruleset) {
        return (long)landlock_create_ruleset((const void *)arg1, (size_t)arg2, (uint32_t)arg3);
    }
    if (number == __NR_landlock_add_rule) {
        return (long)landlock_add_rule((int)arg1, (int)arg2, (const void *)arg3, (uint32_t)arg4);
    }
    if (number == __NR_landlock_restrict_self) {
        return (long)landlock_restrict_self((int)arg1, (uint32_t)arg2);
    }
#endif

#ifdef __NR_seccomp
    if (number == __NR_seccomp) {
        return (long)seccomp((unsigned int)arg1, (unsigned int)arg2, (void *)arg3);
    }
#endif

#ifdef __NR_unshare
    if (number == __NR_unshare) {
        return (long)unshare((int)arg1);
    }
#endif

#ifdef __NR_setns
    if (number == __NR_setns) {
        return (long)setns((int)arg1, (int)arg2);
    }
#endif

#ifdef __NR_clone3
    if (number == __NR_clone3) {
        errno = ENOSYS;
        return -1;
    }
#endif

#ifdef __NR_pidfd_open
    if (number == __NR_pidfd_open) {
        errno = ENOSYS;
        return -1;
    }
#endif
#ifdef __NR_pidfd_send_signal
    if (number == __NR_pidfd_send_signal) {
        errno = ENOSYS;
        return -1;
    }
#endif
#ifdef __NR_pidfd_getfd
    if (number == __NR_pidfd_getfd) {
        errno = ENOSYS;
        return -1;
    }
#endif

#ifdef __NR_close_range
    if (number == __NR_close_range) {
        return (long)close_range((unsigned int)arg1, (unsigned int)arg2, (int)arg3);
    }
#endif

#ifdef __NR_openat2
    if (number == __NR_openat2) {
        return (long)openat2((int)arg1, (const char *)arg2, (cortex_open_how_arg_t)arg3, (size_t)arg4);
    }
#endif

#ifdef __NR_fchmodat2
    if (number == __NR_fchmodat2) {
        return (long)fchmodat2((int)arg1, (const char *)arg2, (mode_t)arg3, (int)arg4);
    }
#endif

#if defined(__NR_statx)
    if (number == __NR_statx) {
        return (long)statx((int)arg1, (const char *)arg2, (int)arg3, (unsigned int)arg4, (struct statx *)arg5);
    }
#endif

#if defined(__NR_faccessat)
    if (number == __NR_faccessat) {
        return (long)faccessat((int)arg1, (const char *)arg2, (int)arg3, 0);
    }
#endif

#if defined(__NR_faccessat2)
    if (number == __NR_faccessat2) {
        return (long)faccessat2((int)arg1, (const char *)arg2, (int)arg3, (int)arg4);
    }
#endif

#if defined(__NR_mknodat)
    if (number == __NR_mknodat) {
        return (long)mknodat((int)arg1, (const char *)arg2, (mode_t)arg3, (dev_t)arg4);
    }
#endif

#if defined(__NR_mknod)
    if (number == __NR_mknod) {
        return (long)mknod((const char *)arg1, (mode_t)arg2, (dev_t)arg3);
    }
#endif

#if defined(__NR_mkfifoat)
    if (number == __NR_mkfifoat) {
        return (long)mkfifoat((int)arg1, (const char *)arg2, (mode_t)arg3);
    }
#endif

    // The ids, as the functions of identity.c answer them (ids.c). 32-bit ARM also has the old
    // calls with 16-bit ids (without "32"): their ids and -1 are 16 bits wide.
#if defined(__NR_getresuid32) && defined(__NR_getresuid)
    if (number == __NR_getresuid || number == __NR_getresgid) {
        uint16_t *out[3] = {(uint16_t *)arg1, (uint16_t *)arg2, (uint16_t *)arg3};
        uid_t r, e, sv;
        if (number == __NR_getresuid) getresuid(&r, &e, &sv);
        else getresgid((gid_t *)&r, (gid_t *)&e, (gid_t *)&sv);
        uid_t v[3] = {r, e, sv};
        for (int i = 0; i < 3; i++) {
            if (out[i]) *out[i] = (uint16_t)(v[i] > 0xfffe ? 0xfffe : v[i]);
        }
        return 0;
    }
#endif
#if defined(__NR_getgroups32) && defined(__NR_getgroups)
    if (number == __NR_getgroups) {
        gid_t groups[CORTEX_IDS_MAX_GROUPS];
        int n = getgroups(CORTEX_IDS_MAX_GROUPS, groups);
        if (n < 0 || (int)arg1 == 0) return n;
        if ((int)arg1 < n) {
            errno = EINVAL;
            return -1;
        }
        for (int i = 0; i < n; i++) ((uint16_t *)arg2)[i] = (uint16_t)groups[i];
        return n;
    }
#endif
    {
        long r = sigsys_id_call(number, arg1, arg2, arg3);
        if (r != LONG_MIN) return r;
    }
    switch (number) {
#if defined(__NR_getuid)
    case __NR_getuid:
#endif
#if defined(__NR_getuid32)
    case __NR_getuid32:
#endif
        return (long)ids_now()->r;
#if defined(__NR_geteuid)
    case __NR_geteuid:
#endif
#if defined(__NR_geteuid32)
    case __NR_geteuid32:
#endif
        return (long)ids_now()->e;
#if defined(__NR_getgid)
    case __NR_getgid:
#endif
#if defined(__NR_getgid32)
    case __NR_getgid32:
#endif
        return (long)ids_now()->gr;
#if defined(__NR_getegid)
    case __NR_getegid:
#endif
#if defined(__NR_getegid32)
    case __NR_getegid32:
#endif
        return (long)ids_now()->ge;
#if defined(__NR_getresuid)
    case __NR_getresuid:
#endif
#if defined(__NR_getresuid32)
    case __NR_getresuid32:
#endif
        return getresuid((uid_t *)arg1, (uid_t *)arg2, (uid_t *)arg3);
#if defined(__NR_getresgid)
    case __NR_getresgid:
#endif
#if defined(__NR_getresgid32)
    case __NR_getresgid32:
#endif
        return getresgid((gid_t *)arg1, (gid_t *)arg2, (gid_t *)arg3);
#if defined(__NR_getgroups)
    case __NR_getgroups:
#endif
#if defined(__NR_getgroups32)
    case __NR_getgroups32:
#endif
        return getgroups((int)arg1, (gid_t *)arg2);
    default:
        break;
    }

    // The other calls that name a file: its path mapped as the functions do (a path that is real
    // already stays as it is, which is what this library's own calls give)
    {
        unsigned paths = syscall_path_args(number);
        if (paths && g_cortex_root_len > 0) {
            char b0[PATH_MAX], b1[PATH_MAX];
            if (paths & 1u) arg1 = syscall_map_path(arg1, b0, sizeof(b0));
            if (paths & 2u) arg2 = syscall_map_path(arg2, paths & 1u ? b1 : b0, sizeof(b0));
            if (paths & 4u) arg3 = syscall_map_path(arg3, b1, sizeof(b1));
            if (paths & 8u) arg4 = syscall_map_path(arg4, b1, sizeof(b1));
            if (hardlinks_maybe_any()) return syscall_with_links(number, (long[]){ (long)arg1, (long)arg2, (long)arg3, (long)arg4, (long)arg5, (long)arg6 });
            return call_orig_syscall(number, arg1, arg2, arg3, arg4, arg5, arg6);
        }
    }

    return call_orig_syscall(number, arg1, arg2, arg3, arg4, arg5, arg6);
}

static void cortex_read_hostname(char *out, size_t cap) {
    if (cap == 0) return;
    int saved_errno = errno;
    if (g_cortex_root[0] != '\0') {
        char path[PATH_MAX];
        size_t n = cortex_append(path, sizeof(path), 0, g_cortex_root, g_cortex_root_len);
        cortex_append(path, sizeof(path), n, "/etc/hostname", 13);
        int fd = (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC, 0);
        if (fd >= 0) {
            char buf[256];
            ssize_t r = (ssize_t)syscall(SYS_read, fd, buf, sizeof(buf) - 1);
            syscall(SYS_close, fd);
            if (r > 0) {
                size_t len = 0;
                while (len < (size_t)r && buf[len] != '\n' && buf[len] != '\r' && buf[len] != ' ' && buf[len] != '\t') {
                    len++;
                }
                if (len > 0) {
                    if (len >= cap) len = cap - 1;
                    memcpy(out, buf, len);
                    out[len] = '\0';
                    errno = saved_errno;
                    return;
                }
            }
        }
    }
    cortex_copy_cstr(out, cap, "localhost");
    errno = saved_errno;
}

int gethostname(char *name, size_t len) {
    if (!name) {
        errno = EFAULT;
        return -1;
    }
    char host[256];
    cortex_read_hostname(host, sizeof(host));
    size_t hlen = strlen(host);
    if (len == 0 || hlen >= len) {
        if (len > 0) memcpy(name, host, len);
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(name, host, hlen + 1);
    return 0;
}

int uname(struct utsname *buf) {
    static int (*orig_uname)(struct utsname *) = NULL;
    if (!orig_uname) orig_uname = (int (*)(struct utsname *))dlsym(RTLD_NEXT, "uname");
    int ret = orig_uname ? orig_uname(buf) : (int)call_orig_syscall(SYS_uname, (unsigned long)buf, 0, 0, 0, 0, 0);
    if (ret == 0 && buf) {
        cortex_read_hostname(buf->nodename, sizeof(buf->nodename));
    }
    return ret;
}

#endif /* !CORTEX_HOST_TEST */
