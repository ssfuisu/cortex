// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Opening, creating and inspecting files: open, fopen, temporary files, directories, the stat family.

#ifndef CORTEX_HOST_TEST

// Files of /proc that Android's SELinux policy keeps from apps (untrusted_app may not read
// proc_version, proc_stat, proc_loadavg, proc_uptime, most of /proc/sys): where the kernel refuses
// one, its content is made from what an app may ask for (uname(), sysinfo(), the clocks, the
// number of processors) and handed out as a file of its own (a memfd). Programs that need them
// failed: LibreOffice's oosplash ("/proc not mounted" without /proc/version), uptime ("Cannot get
// system uptime"), ps ("Unable to get system boot time", wrong START times), vmstat ("Unable to
// create vmstat structure"), top (no CPU use), Node's os.cpus() (empty: a build tool that starts
// one worker per processor started none), bubblewrap (/proc/sys/kernel/overflowuid). A file the
// kernel lets the app read is read as it is.
enum {
    SYNTH_PROC_NONE = 0,
    SYNTH_PROC_VERSION,
    SYNTH_PROC_UPTIME,
    SYNTH_PROC_LOADAVG,
    SYNTH_PROC_STAT,
    SYNTH_PROC_VMSTAT,
    SYNTH_PROC_OVERFLOWUID,
    SYNTH_PROC_OVERFLOWGID,
    SYNTH_PROC_PID_MAX,
    SYNTH_PROC_NGROUPS_MAX,
    SYNTH_PROC_CAP_LAST_CAP,
    SYNTH_PROC_HOSTNAME,
    SYNTH_PROC_OSRELEASE,
    SYNTH_PROC_FILE_MAX,
    SYNTH_PROC_NR_OPEN,
};

static int synth_proc_kind(const char *path) {
    if (!path || strncmp(path, "/proc/", 6) != 0) return SYNTH_PROC_NONE;
    const char *p = path + 6;
    if (strcmp(p, "version") == 0) return SYNTH_PROC_VERSION;
    if (strcmp(p, "uptime") == 0) return SYNTH_PROC_UPTIME;
    if (strcmp(p, "loadavg") == 0) return SYNTH_PROC_LOADAVG;
    if (strcmp(p, "stat") == 0) return SYNTH_PROC_STAT;
    if (strcmp(p, "vmstat") == 0) return SYNTH_PROC_VMSTAT;
    if (strncmp(p, "sys/kernel/", 11) == 0) {
        p += 11;
        if (strcmp(p, "overflowuid") == 0) return SYNTH_PROC_OVERFLOWUID;
        if (strcmp(p, "overflowgid") == 0) return SYNTH_PROC_OVERFLOWGID;
        if (strcmp(p, "pid_max") == 0) return SYNTH_PROC_PID_MAX;
        if (strcmp(p, "ngroups_max") == 0) return SYNTH_PROC_NGROUPS_MAX;
        if (strcmp(p, "cap_last_cap") == 0) return SYNTH_PROC_CAP_LAST_CAP;
        if (strcmp(p, "hostname") == 0) return SYNTH_PROC_HOSTNAME;
        if (strcmp(p, "osrelease") == 0) return SYNTH_PROC_OSRELEASE;
        return SYNTH_PROC_NONE;
    }
    if (strcmp(p, "sys/fs/file-max") == 0) return SYNTH_PROC_FILE_MAX;
    if (strcmp(p, "sys/fs/nr_open") == 0) return SYNTH_PROC_NR_OPEN;
    return SYNTH_PROC_NONE;
}

static int is_proc_version_path(const char *path) {
    return synth_proc_kind(path) != SYNTH_PROC_NONE;
}

// The highest capability of the running kernel: CAP_CHECKPOINT_RESTORE (40) since 5.9, CAP_BPF
// (39) in 5.8, CAP_PERFMON (38) in 5.8's first release candidates, CAP_AUDIT_READ (37) before
static int synth_cap_last_cap(const char *release) {
    int major = 0, minor = 0;
    if (sscanf(release, "%d.%d", &major, &minor) != 2) return 40;
    if (major > 5 || (major == 5 && minor >= 9)) return 40;
    if (major == 5 && minor == 8) return 39;
    return 37;
}

// The content of a synthetic file into buf; its length (0: not one of them)
static size_t synth_proc_content(int kind, char *buf, size_t cap) {
    struct utsname u;
    struct sysinfo si;
    struct timespec ts;
    int n = 0;
    memset(&u, 0, sizeof(u));
    memset(&si, 0, sizeof(si));
    switch (kind) {
    case SYNTH_PROC_VERSION:
        if (uname(&u) != 0) {
            n = snprintf(buf, cap, "Linux version 6.1.0-android (cortex@localhost) (gcc) #1 SMP PREEMPT\n");
        } else {
            n = snprintf(buf, cap, "Linux version %s (cortex@localhost) (gcc) %s\n",
                         u.release[0] ? u.release : "6.1.0-android", u.version[0] ? u.version : "#1 SMP PREEMPT");
        }
        break;
    case SYNTH_PROC_UPTIME:
    case SYNTH_PROC_STAT: {
        if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) memset(&ts, 0, sizeof(ts));
        long ncpu = sysconf(_SC_NPROCESSORS_CONF);
        if (ncpu < 1) ncpu = 1;
        if (ncpu > 1024) ncpu = 1024;
        unsigned long long centis = (unsigned long long)ts.tv_sec * 100ULL + (unsigned long long)ts.tv_nsec / 10000000ULL;
        if (kind == SYNTH_PROC_UPTIME) {
            // the idle time of all processors is not known to an app: given as all of it, like
            // the "cpu" lines of /proc/stat below
            unsigned long long idle = centis * (unsigned long long)ncpu;
            n = snprintf(buf, cap, "%llu.%02llu %llu.%02llu\n", centis / 100, centis % 100, idle / 100, idle % 100);
            break;
        }
        // Times in USER_HZ (1/100 s). What each processor did is not known to an app: all of its
        // time is counted as idle (top shows 0 % used rather than nothing at all)
        size_t len = 0;
        int k = snprintf(buf, cap, "cpu  0 0 0 %llu 0 0 0 0 0 0\n", centis * (unsigned long long)ncpu);
        if (k < 0 || (size_t)k >= cap) return 0;
        len = (size_t)k;
        for (long i = 0; i < ncpu; i++) {
            k = snprintf(buf + len, cap - len, "cpu%ld 0 0 0 %llu 0 0 0 0 0 0\n", i, centis);
            if (k < 0 || (size_t)k >= cap - len) return 0;
            len += (size_t)k;
        }
        struct timespec now;
        if (clock_gettime(CLOCK_REALTIME, &now) != 0) memset(&now, 0, sizeof(now));
        long long btime = (long long)now.tv_sec - (long long)ts.tv_sec;
        // "processes" counts the forks since boot, which an app cannot know: 0, as intr and ctxt
        k = snprintf(buf + len, cap - len,
                     "intr 0\nctxt 0\nbtime %lld\nprocesses 0\nprocs_running 1\nprocs_blocked 0\nsoftirq 0 0 0 0 0 0 0 0 0 0 0\n",
                     btime);
        if (k < 0 || (size_t)k >= cap - len) return 0;
        return len + (size_t)k;
    }
    case SYNTH_PROC_LOADAVG: {
        (void)sysinfo(&si);
        // In hundredths, without the floating-point formats: a locale with a decimal comma would
        // turn them into "1,50", which no reader of /proc expects
        unsigned long l[3];
        for (int i = 0; i < 3; i++) {
            l[i] = (unsigned long)(((unsigned long long)si.loads[i] * 100ULL + (1ULL << (SI_LOAD_SHIFT - 1))) >> SI_LOAD_SHIFT);
        }
        n = snprintf(buf, cap, "%lu.%02lu %lu.%02lu %lu.%02lu 1/%u %d\n", l[0] / 100, l[0] % 100, l[1] / 100, l[1] % 100,
                     l[2] / 100, l[2] % 100, si.procs ? (unsigned)si.procs : 1u, (int)getpid());
        break;
    }
    case SYNTH_PROC_VMSTAT: {
        // free memory as sysinfo() has it; the counters of paging and swapping are not known to an app
        (void)sysinfo(&si);
        long page = sysconf(_SC_PAGESIZE);
        if (page <= 0) page = 4096;
        unsigned long long unit = si.mem_unit ? si.mem_unit : 1;
        n = snprintf(buf, cap,
                     "nr_free_pages %llu\nnr_dirty 0\nnr_writeback 0\npgpgin 0\npgpgout 0\npswpin 0\npswpout 0\n"
                     "pgalloc_normal 0\npgfree 0\npgfault 0\npgmajfault 0\n",
                     (unsigned long long)si.freeram * unit / (unsigned long long)page);
        break;
    }
    case SYNTH_PROC_OVERFLOWUID:
    case SYNTH_PROC_OVERFLOWGID:
        n = snprintf(buf, cap, "65534\n");
        break;
    case SYNTH_PROC_PID_MAX:
        n = snprintf(buf, cap, "4194304\n"); // the most a 64-bit kernel allows: no pid is above it
        break;
    case SYNTH_PROC_NGROUPS_MAX:
        n = snprintf(buf, cap, "65536\n");
        break;
    case SYNTH_PROC_CAP_LAST_CAP:
        n = snprintf(buf, cap, "%d\n", uname(&u) == 0 ? synth_cap_last_cap(u.release) : 40);
        break;
    case SYNTH_PROC_HOSTNAME:
        n = snprintf(buf, cap, "%s\n", uname(&u) == 0 && u.nodename[0] ? u.nodename : "localhost");
        break;
    case SYNTH_PROC_OSRELEASE:
        n = snprintf(buf, cap, "%s\n", uname(&u) == 0 ? u.release : "6.1.0-android");
        break;
    case SYNTH_PROC_FILE_MAX:
        n = snprintf(buf, cap, "9223372036854775807\n");
        break;
    case SYNTH_PROC_NR_OPEN:
        n = snprintf(buf, cap, "1048576\n");
        break;
    default:
        return 0;
    }
    if (n <= 0) return 0;
    return ((size_t)n < cap) ? (size_t)n : cap - 1;
}

#define SYNTH_PROC_CAP 65536

static size_t synth_proc_size(const char *path) {
    char *buf = malloc(SYNTH_PROC_CAP);
    if (!buf) return 0;
    size_t len = synth_proc_content(synth_proc_kind(path), buf, SYNTH_PROC_CAP);
    free(buf);
    return len;
}

// As the kernel shows files of /proc: size 0 (their content is made when read); /proc/version kept
// its length, which programs never relied on either way
static void fill_synthetic_proc_version_stat(const char *path, struct stat *st) {
    if (!st) return;
    int kind = synth_proc_kind(path);
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG | ((kind >= SYNTH_PROC_OVERFLOWUID) ? 0644 : 0444);
    st->st_nlink = 1;
    st->st_ino = 0x70726f63UL + (unsigned long)kind;
    st->st_blksize = 4096;
    st->st_size = kind == SYNTH_PROC_VERSION ? (off_t)synth_proc_size(path) : 0;
}

static void fill_synthetic_proc_version_statx(const char *path, struct statx *sx) {
    if (!sx) return;
    struct stat st;
    fill_synthetic_proc_version_stat(path, &st);
    memset(sx, 0, sizeof(*sx));
    sx->stx_mask = STATX_BASIC_STATS;
    sx->stx_blksize = 4096;
    sx->stx_nlink = 1;
    sx->stx_mode = (uint16_t)st.st_mode;
    sx->stx_ino = (uint64_t)st.st_ino;
    sx->stx_size = (uint64_t)st.st_size;
}

static int is_proc_version_fallback_err(int err) {
    return err == EACCES || err == EPERM || err == ENOENT;
}

static void synth_fd_track(int fd, int kind);

static int open_synthetic_proc_version(const char *path, int flags) {
    if ((flags & O_ACCMODE) != O_RDONLY) {
        errno = EACCES;
        return -1;
    }
    char *buf = malloc(SYNTH_PROC_CAP);
    if (!buf) {
        errno = ENOMEM;
        return -1;
    }
    size_t len = synth_proc_content(synth_proc_kind(path), buf, SYNTH_PROC_CAP);
    if (len == 0) {
        free(buf);
        errno = EACCES;
        return -1;
    }
    int fd = -1;
#ifdef __NR_memfd_create
    fd = (int)syscall(__NR_memfd_create, "proc", MFD_CLOEXEC);
    if (fd >= 0) {
        ssize_t w = write(fd, buf, len);
        if (w == (ssize_t)len && lseek(fd, 0, SEEK_SET) == 0) {
            free(buf);
            if ((flags & O_CLOEXEC) == 0) fcntl(fd, F_SETFD, 0);
            synth_fd_track(fd, synth_proc_kind(path));
            return fd;
        }
        syscall(SYS_close, fd);
    }
#endif
    int pfd[2];
    if (len <= 4096 && pipe2(pfd, (flags & O_CLOEXEC) ? O_CLOEXEC : 0) == 0) {
        ssize_t w = write(pfd[1], buf, len);
        syscall(SYS_close, pfd[1]);
        if (w == (ssize_t)len) {
            free(buf);
            return pfd[0];
        }
        syscall(SYS_close, pfd[0]);
    }
    free(buf);
    errno = EACCES;
    return -1;
}

// The made files whose content changes (uptime, loadavg, stat, vmstat), by descriptor: rewound to
// their start with lseek(), they are made again, as the kernel makes its own on every read.
// procps-ng's library keeps /proc/stat and /proc/vmstat open and rewinds them for each sample, so
// "vmstat 1" and top read the first sample again and again. The device and inode tell the file
// from another that got its number after it was closed out of the hook's sight (fclose()).
#define SYNTH_FD_CAP 1024
static struct {
    unsigned char kind;
    dev_t dev;
    ino_t ino;
} g_synth_fds[SYNTH_FD_CAP];

static int synth_kind_changes(int kind) {
    return kind == SYNTH_PROC_UPTIME || kind == SYNTH_PROC_LOADAVG || kind == SYNTH_PROC_STAT ||
           kind == SYNTH_PROC_VMSTAT;
}

static void synth_fd_track(int fd, int kind) {
    if (fd < 0 || fd >= SYNTH_FD_CAP || !synth_kind_changes(kind)) return;
    struct stat st;
    if (fstat(fd, &st) != 0) return;
    g_synth_fds[fd].dev = st.st_dev;
    g_synth_fds[fd].ino = st.st_ino;
    __atomic_store_n(&g_synth_fds[fd].kind, (unsigned char)kind, __ATOMIC_RELEASE);
}

static inline void synth_fd_forget(int fd) {
    if (fd >= 0 && fd < SYNTH_FD_CAP && g_synth_fds[fd].kind) __atomic_store_n(&g_synth_fds[fd].kind, 0, __ATOMIC_RELEASE);
}

// fd's entry, copied to newfd (dup2, dup3): a copy of a made file is made again on a rewind too
static void synth_fd_copy(int oldfd, int newfd) {
    if (newfd < 0 || newfd >= SYNTH_FD_CAP) return;
    int kind = (oldfd >= 0 && oldfd < SYNTH_FD_CAP) ? __atomic_load_n(&g_synth_fds[oldfd].kind, __ATOMIC_ACQUIRE) : 0;
    if (!kind) {
        synth_fd_forget(newfd);
        return;
    }
    __atomic_store_n(&g_synth_fds[newfd].kind, 0, __ATOMIC_RELEASE);
    g_synth_fds[newfd].dev = g_synth_fds[oldfd].dev;
    g_synth_fds[newfd].ino = g_synth_fds[oldfd].ino;
    __atomic_store_n(&g_synth_fds[newfd].kind, (unsigned char)kind, __ATOMIC_RELEASE);
}

// Before a rewind of fd to its start: its content made again, if it is one of these files. 1 when
// it was.
static int synth_fd_refresh(int fd) {
    if (fd < 0 || fd >= SYNTH_FD_CAP) return 0;
    // One registration's kind and file: the entry read twice, the same both times
    int kind = __atomic_load_n(&g_synth_fds[fd].kind, __ATOMIC_ACQUIRE);
    if (!kind) return 0;
    dev_t dev = g_synth_fds[fd].dev;
    ino_t ino = g_synth_fds[fd].ino;
    int saved = errno;
    // A private copy of the descriptor, checked and written through: should another thread close
    // fd and get its number for another file meanwhile, the copy still is the file seen here
    int own = (int)syscall(SYS_fcntl, fd, F_DUPFD_CLOEXEC, 0);
    if (own < 0) {
        errno = saved;
        return 0;
    }
    int done = 0;
    struct stat st;
    if (__atomic_load_n(&g_synth_fds[fd].kind, __ATOMIC_ACQUIRE) != kind || g_synth_fds[fd].dev != dev ||
        g_synth_fds[fd].ino != ino) {
        // registered again meanwhile: left for the next rewind
    } else if (fstat(own, &st) != 0 || st.st_dev != dev || st.st_ino != ino) {
        synth_fd_forget(fd);
    } else {
        char *buf = malloc(SYNTH_PROC_CAP);
        size_t len = buf ? synth_proc_content(kind, buf, SYNTH_PROC_CAP) : 0;
        if (len > 0 && pwrite(own, buf, len, 0) == (ssize_t)len) {
            if (ftruncate(own, (off_t)len) != 0) { /* the old tail stays: the length is what was read */ }
            done = 1;
        }
        free(buf);
    }
    syscall(SYS_close, own);
    errno = saved;
    return done;
}

// stdio's rewinds (rewind(), fseek(f, 0, SEEK_SET)) reach glibc's own lseek, not the one below, and
// may be served from what the stream has read already: after the file is made again, the stream
// lets that go (fflush() of a stream being read), so the next read comes from the file
static void synth_stream_rewinding(FILE *stream) {
    if (stream && synth_fd_refresh(fileno(stream))) fflush(stream);
}

void rewind(FILE *stream) {
    static void (*orig)(FILE *) = NULL;
    if (!orig) orig = (void (*)(FILE *))cortex_next((void *)rewind, "rewind");
    synth_stream_rewinding(stream);
    if (orig) orig(stream);
}

int fseek(FILE *stream, long offset, int whence) {
    static int (*orig)(FILE *, long, int) = NULL;
    if (!orig) orig = (int (*)(FILE *, long, int))cortex_next((void *)fseek, "fseek");
    if (offset == 0 && whence == SEEK_SET) synth_stream_rewinding(stream);
    if (!orig) {
        errno = ENOSYS;
        return -1;
    }
    return orig(stream, offset, whence);
}

int fseeko(FILE *stream, off_t offset, int whence) {
    static int (*orig)(FILE *, off_t, int) = NULL;
    if (!orig) orig = (int (*)(FILE *, off_t, int))cortex_next((void *)fseeko, "fseeko");
    if (offset == 0 && whence == SEEK_SET) synth_stream_rewinding(stream);
    if (!orig) {
        errno = ENOSYS;
        return -1;
    }
    return orig(stream, offset, whence);
}

off_t lseek(int fd, off_t offset, int whence) {
    static off_t (*orig)(int, off_t, int) = NULL;
    if (!orig) orig = (off_t (*)(int, off_t, int))cortex_next((void *)lseek, "lseek");
    if (offset == 0 && whence == SEEK_SET) synth_fd_refresh(fd);
    if (!orig) return (off_t)syscall(SYS_lseek, fd, (long)offset, whence);
    return orig(fd, offset, whence);
}

// (32-bit ARM: Ubuntu builds with a 64-bit off_t, so lseek() above is lseek64 already, see cortex_next)
#if !defined(__LP64__) && !defined(__USE_FILE_OFFSET64)
off64_t lseek64(int fd, off64_t offset, int whence) {
    static off64_t (*orig)(int, off64_t, int) = NULL;
    if (!orig) orig = (off64_t (*)(int, off64_t, int))dlsym(RTLD_NEXT, "lseek64");
    if (offset == 0 && whence == SEEK_SET) synth_fd_refresh(fd);
    if (!orig) {
        errno = ENOSYS;
        return -1;
    }
    return orig(fd, offset, whence);
}
#endif

// The process a /proc path is of ("/proc/123", "/proc/self/status", "/proc/thread-self/..."), with
// the rest of the path after it in *rest; 0 for another path
static pid_t proc_path_pid(const char *path, const char **rest) {
    if (!path || !cortex_has_prefix(path, "/proc/", 6)) return 0;
    const char *p = path + 6;
    pid_t pid = 0;
    if (strncmp(p, "self", 4) == 0 && (p[4] == '/' || p[4] == '\0')) {
        pid = getpid();
        p += 4;
    } else if (strncmp(p, "thread-self", 11) == 0 && (p[11] == '/' || p[11] == '\0')) {
        pid = getpid();
        p += 11;
    } else {
        if (*p < '1' || *p > '9') return 0;
        long v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            if (v > INT_MAX) return 0;
            p++;
        }
        if (*p != '/' && *p != '\0') return 0;
        pid = (pid_t)v;
    }
    if (rest) *rest = p;
    return pid;
}

// The ids a process of the app presents: 1 when they are not the app's own, 0 when they are (a
// process of "cortex-api no-fakeroot", whose kernel ids are its own), -1 when they cannot be read
static int proc_presented_ids(pid_t pid, cortex_ids_t *ids) {
    ids_load_app();
    uid_t app = __atomic_load_n(&g_app_uid, __ATOMIC_RELAXED);
    if (app == (uid_t)-1) return -1;
    int saved = errno;
    int ok = ids_of_pid(pid, ids) == 0;
    errno = saved;
    if (!ok) return -1;
    return ids->e != app ? 1 : 0;
}

// pathname as a path of /proc when it is one: itself when absolute, else joined to dirfd's
// directory when that is in /proc (htop opens "status" and stats "123" from /proc's descriptors)
static const char *proc_at_path(int dirfd, const char *pathname, char *out, size_t size) {
    if (!pathname) return NULL;
    if (pathname[0] == '/') return pathname;
    if (dirfd < 0) return NULL;
    char link[64], dir[PATH_MAX];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", dirfd);
    int saved = errno;
    ssize_t n = (ssize_t)syscall(SYS_readlinkat, AT_FDCWD, link, dir, sizeof(dir) - 1);
    errno = saved;
    if (n <= 0) return NULL;
    dir[n] = '\0';
    if (strncmp(dir, "/proc", 5) != 0 || (dir[5] != '/' && dir[5] != '\0')) return NULL;
    if ((size_t)snprintf(out, size, "%s/%s", dir, pathname) >= size) return NULL;
    return out;
}

// Whether a name given with a directory descriptor may be a /proc one whose owner is presented
// (only those are worth finding the directory of: every file of the rootfs is the app's): a
// process ("123", "self"), or what is in a process's directory ("status", "task"...)
static int proc_name_worth_resolving(const char *name) {
    if (!name) return 0;
    if (name[0] == '/') return name[1] == 'p' && name[2] == 'r'; // (/proc: every other path, at two letters)
    if (name[0] >= '1' && name[0] <= '9') return 1;
    return strncmp(name, "self", 4) == 0 || strncmp(name, "thread-self", 11) == 0 || strncmp(name, "task", 4) == 0 ||
           strcmp(name, "status") == 0 || strcmp(name, "stat") == 0 || strcmp(name, "statm") == 0 ||
           strcmp(name, "cmdline") == 0 || strcmp(name, "environ") == 0 || strcmp(name, "comm") == 0;
}

// stat() of /proc/PID and what is in it: the kernel gives them to the process's real user, the app,
// which was presented as root for every process, so "ps" showed root for a user's programs and
// "ps -u USER" and "pgrep -u USER" found none of them. They are the user the process presents.
// 1 when uid and gid are set.
static int proc_present_owner(const char *pathname, int follow, uid_t *uid, gid_t *gid) {
    const char *rest = NULL;
    pid_t pid = proc_path_pid(pathname, &rest);
    if (pid <= 0) return 0;
    // A link of the process's that is followed to another file (fd/N, cwd, root, exe...): that
    // file's own owner (the link itself, asked for with lstat(), is the process's: /proc/PID/cwd,
    // root, exe, fd/N, or the same of /proc/PID/task/TID, and nothing past them)
    const char *link = rest;
    if (strncmp(link, "/task/", 6) == 0 && link[6] >= '1' && link[6] <= '9') {
        link += 6;
        while (*link >= '0' && *link <= '9') link++;
    }
    int link_itself = 0;
    if (!follow) {
        if (strcmp(link, "/cwd") == 0 || strcmp(link, "/root") == 0 || strcmp(link, "/exe") == 0) {
            link_itself = 1;
        } else if (strncmp(link, "/fd/", 4) == 0 && link[4] >= '0' && link[4] <= '9') {
            const char *p = link + 4;
            while (*p >= '0' && *p <= '9') p++;
            link_itself = *p == '\0';
        }
    }
    if (!link_itself && (strstr(rest, "/fd/") || strstr(rest, "/cwd") || strstr(rest, "/root") || strstr(rest, "/exe") ||
        strstr(rest, "/map_files/") || strstr(rest, "/ns/"))) {
        return 0;
    }
    ids_load_app();
    uid_t app = __atomic_load_n(&g_app_uid, __ATOMIC_RELAXED);
    if (app == (uid_t)-1 || !uid || *uid != app) return 0;
    cortex_ids_t ids;
    int r = proc_presented_ids(pid, &ids);
    if (r < 0) return 0;
    if (r == 0) return 1; // the app's own user: what the kernel says
    *uid = ids.e;
    if (gid && *gid == __atomic_load_n(&g_app_gid, __ATOMIC_RELAXED)) *gid = ids.ge;
    return 1;
}

static int is_proc_status_path(const char *pathname) {
    const char *rest = NULL;
    if (proc_path_pid(pathname, &rest) <= 0) return 0;
    if (strcmp(rest, "/status") == 0) return 1;
    // /proc/PID/task/TID/status
    if (strncmp(rest, "/task/", 6) != 0) return 0;
    rest += 6;
    if (*rest < '1' || *rest > '9') return 0;
    while (*rest >= '0' && *rest <= '9') rest++;
    return strcmp(rest, "/status") == 0;
}

// pread64()'s offset as the arguments of syscall(): 32-bit ARM has it in a pair of registers that starts
// with an even one
#if defined(__arm__)
#define CORTEX_PREAD_OFFSET(off) 0L, (long)(uint32_t)(off), (long)(uint32_t)((unsigned long long)(off) >> 32)
#else
#define CORTEX_PREAD_OFFSET(off) (long)(off)
#endif

#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 0x0002U
#endif
#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#define F_SEAL_SEAL 0x0001
#define F_SEAL_SHRINK 0x0002
#define F_SEAL_GROW 0x0004
#define F_SEAL_WRITE 0x0008
#endif

// A descriptor to read a copy in memory of these bytes from, for an open with these flags; -1 without one
static int memory_file(const char *name, const void *data, size_t len, int flags) {
#ifdef __NR_memfd_create
    int mfd = (int)syscall(__NR_memfd_create, name, MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (mfd < 0) return -1;
    if (pwrite(mfd, data, len, 0) != (ssize_t)len) {
        syscall(SYS_close, mfd);
        return -1;
    }
    // a read-only descriptor of it, as the open asked for; where Android refuses to open a memfd again
    // (API 35), the memfd itself, sealed against writes
    char self[64];
    snprintf(self, sizeof(self), "/proc/self/fd/%d", mfd);
    int ro = (int)syscall(SYS_openat, AT_FDCWD, self, O_RDONLY | ((flags & O_CLOEXEC) ? O_CLOEXEC : 0), 0);
    if (ro >= 0) {
        syscall(SYS_close, mfd);
        return ro;
    }
    syscall(SYS_fcntl, mfd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL);
    if ((flags & O_CLOEXEC) == 0) syscall(SYS_fcntl, mfd, F_SETFD, 0);
    return mfd;
#else
    return -1;
#endif
}

// An opened /proc/PID/status, with the ids the process presents on its Uid:, Gid: and Groups: lines
// in place of the app's (what "ps", "top" and "pgrep" read a process's user from): a copy in memory,
// or fd itself when there is nothing to change.
static int proc_status_presented(const char *pathname, int fd, int flags) {
    if (fd < 0 || (flags & O_ACCMODE) != O_RDONLY || !is_proc_status_path(pathname)) return fd;
    cortex_ids_t ids;
    if (proc_presented_ids(proc_path_pid(pathname, NULL), &ids) != 1) return fd;
    int saved = errno;
    size_t cap = 16384, len = 0;
    char *in = malloc(cap), *out = malloc(cap + 512);
    if (!in || !out) goto keep;
    for (;;) {
        ssize_t n = pread(fd, in + len, cap - 1 - len, (off_t)len);
        if (n < 0) goto keep;
        if (n == 0) break;
        len += (size_t)n;
        if (len >= cap - 1) goto keep;
    }
    in[len] = '\0';
    uid_t app_uid = __atomic_load_n(&g_app_uid, __ATOMIC_RELAXED);
    gid_t app_gid = __atomic_load_n(&g_app_gid, __ATOMIC_RELAXED);
    size_t o = 0;
    int changed = 0;
    for (char *line = in; *line;) {
        char *nl = strchr(line, '\n');
        size_t ll = nl ? (size_t)(nl - line) + 1 : strlen(line);
        unsigned long a, b, c, d;
        int n = -1;
        if (strncmp(line, "Uid:", 4) == 0 && sscanf(line + 4, "%lu %lu %lu %lu", &a, &b, &c, &d) == 4 && b == app_uid) {
            n = snprintf(out + o, cap + 512 - o, "Uid:\t%u\t%u\t%u\t%u\n", (unsigned)ids.r, (unsigned)ids.e,
                         (unsigned)ids.s, (unsigned)ids.e);
        } else if (strncmp(line, "Gid:", 4) == 0 && sscanf(line + 4, "%lu %lu %lu %lu", &a, &b, &c, &d) == 4 &&
                   b == app_gid) {
            n = snprintf(out + o, cap + 512 - o, "Gid:\t%u\t%u\t%u\t%u\n", (unsigned)ids.gr, (unsigned)ids.ge,
                         (unsigned)ids.gs, (unsigned)ids.ge);
        } else if (strncmp(line, "Groups:", 7) == 0) {
            n = snprintf(out + o, cap + 512 - o, "Groups:\t");
            for (int i = 0; i < ids.ngroups && n > 0 && o + (size_t)n < cap + 400; i++) {
                n += snprintf(out + o + n, cap + 512 - o - n, "%u ", (unsigned)ids.groups[i]);
            }
            if (n > 0) n += snprintf(out + o + n, cap + 512 - o - n, "\n");
        }
        if (n > 0 && o + (size_t)n < cap + 512) {
            o += (size_t)n;
            changed = 1;
        } else {
            if (o + ll >= cap + 512) goto keep;
            memcpy(out + o, line, ll);
            o += ll;
        }
        line += ll;
    }
    if (changed) {
        int copy = memory_file("status", out, o, flags);
        if (copy >= 0) {
            syscall(SYS_close, fd);
            fd = copy;
        }
    }
keep:
    free(in);
    free(out);
    errno = saved;
    return fd;
}

// /proc/PID/auxv, and /proc/PID/task/TID/auxv
static int is_proc_auxv_path(const char *pathname) {
    const char *rest = NULL;
    if (proc_path_pid(pathname, &rest) <= 0) return 0;
    if (strncmp(rest, "/task/", 6) == 0 && rest[6] >= '1' && rest[6] <= '9') {
        rest += 6;
        while (*rest >= '0' && *rest <= '9') rest++;
    }
    return strcmp(rest, "/auxv") == 0;
}

// The address of the stack where the kernel put the arguments of a process: the 28th field of
// /proc/PID/stat, 0 when it does not say
static unsigned long long proc_start_stack(pid_t pid) {
    char stat_line[2048];
    if (read_proc_entries(pid, "stat", stat_line, sizeof(stat_line)) <= 0) return 0;
    char *p = strrchr(stat_line, ')'); // the name, the second field, can hold anything
    for (int field = 2; p && field < 28; field++) {
        p = strchr(p, ' ');
        if (p) p++;
    }
    return p ? strtoull(p, NULL, 10) : 0;
}

#define CORTEX_AUXV_MAX 64

// /proc/PID/mem of a process, to read its memory; -1 when that is not allowed
static int open_proc_mem(pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/mem", (int)pid);
    return (int)cortex_libc_syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC);
}

// The address of the auxiliary vector that follows the arguments at `at` in the memory of a process: argc,
// the arguments and a NULL, the environment and a NULL, then the vector. 0 when it cannot be read.
static unsigned long long find_auxv_after(int mem, unsigned long long at) {
    uintptr_t words[512];
    int nulls = -1; // argc is still to come
    if (at == 0 || at % sizeof(words[0]) != 0) return 0;
    for (int block = 0; block < 4096; block++) {
        ssize_t got = (ssize_t)syscall(SYS_pread64, mem, words, sizeof(words), CORTEX_PREAD_OFFSET(at));
        if (got < (ssize_t)sizeof(words[0])) break;
        for (size_t i = 0; i < (size_t)got / sizeof(words[0]); i++) {
            at += sizeof(words[0]);
            if (nulls < 0) nulls = 0;
            else if (words[i] == 0 && ++nulls == 2) return at;
        }
    }
    return 0;
}

// The auxiliary vector as it is on the stack of a process, where the runner and the hook corrected it
// (traced_start.h). known is the kernel's copy of it: the one on the stack has the same types in the
// same places. How many entries, the last (AT_NULL) included; 0 when it cannot be read.
static int stack_auxv(pid_t pid, const ElfW(auxv_t) *known, int n, ElfW(auxv_t) *out) {
    unsigned long long start = proc_start_stack(pid);
    int mem = start ? open_proc_mem(pid) : -1;
    if (mem < 0) return 0;
    unsigned long long at = find_auxv_after(mem, start);
    size_t size = (size_t)n * sizeof(*out);
    int found = at != 0 && (ssize_t)syscall(SYS_pread64, mem, out, size, CORTEX_PREAD_OFFSET(at)) == (ssize_t)size;
    cortex_libc_syscall(SYS_close, mem);
    for (int i = 0; found && i < n; i++) {
        if (out[i].a_type != known[i].a_type) found = 0;
    }
    return found ? n : 0;
}

// An opened /proc/PID/auxv of a program of Cortex: the kernel's vector describes the runner it started,
// and debuggers, which find the program and its dynamic linker with it, found neither (#123): gdb and
// radare2 set no breakpoint, and Frida ended with "Unable to locate the libc". The corrected vector, in
// memory, or fd itself for another process.
static int proc_auxv_presented(const char *pathname, int fd, int flags) {
    if (fd < 0 || (flags & O_ACCMODE) != O_RDONLY || !is_proc_auxv_path(pathname)) return fd;
    int saved = errno;
    pid_t pid = proc_path_pid(pathname, NULL);
    ElfW(auxv_t) known[CORTEX_AUXV_MAX], own[CORTEX_AUXV_MAX];
    ssize_t len = (ssize_t)syscall(SYS_pread64, fd, known, sizeof(known), CORTEX_PREAD_OFFSET(0));
    int n = 0;
    while (len > 0 && (size_t)(n + 1) * sizeof(known[0]) <= (size_t)len && known[n].a_type != AT_NULL) n++;
    // (a process of another architecture, whose entries have another size, ends in no AT_NULL here or has
    // no such page size)
    int whole = 0;
    if (len > 0 && (size_t)(n + 1) * sizeof(known[0]) <= (size_t)len) {
        for (int i = 0; i < n; i++) whole |= known[i].a_type == AT_PAGESZ && known[i].a_un.a_val == (uintptr_t)getauxval(AT_PAGESZ);
    }
    if (whole) {
        n++;
        const ElfW(auxv_t) *kernel = pid == getpid() ? (const ElfW(auxv_t) *)getauxval(AT_CORTEX_KERNEL_AUXV) : NULL;
        if (kernel) memcpy(own, kernel, (size_t)n * sizeof(own[0]));
        if ((kernel || stack_auxv(pid, known, n, own)) && memcmp(own, known, (size_t)n * sizeof(own[0])) != 0) {
            int copy = memory_file("auxv", own, (size_t)n * sizeof(own[0]), flags);
            if (copy >= 0) {
                syscall(SYS_close, fd);
                fd = copy;
            }
        }
    }
    errno = saved;
    return fd;
}

static int proc_file_presented(const char *pathname, int fd, int flags) {
    return proc_auxv_presented(pathname, proc_status_presented(pathname, fd, flags), flags);
}

#ifndef O_TMPFILE
#define O_TMPFILE (020000000 | 00200000)
#endif

static inline int open_needs_mode(int flags) {
#ifdef O_TMPFILE
    return ((flags & O_CREAT) != 0) || ((flags & O_TMPFILE) == O_TMPFILE);
#else
    return (flags & O_CREAT) != 0;
#endif
}

// The app is root for the programs it runs, and root puts names in every directory and takes them out
// whatever the mode of the directory; the app does not. A directory that is the app's own can have lost
// its owner's rights: an earlier version left the directories dpkg makes (with mode 0) at mode 0 when the
// chmod that follows did not take effect, and a package can ship a read-only one (#44). When a call that
// makes or removes a name is refused in such a directory, the directory is given its owner's rights and the
// call is made once more. Returns 1 when the directory was repaired (the call can be made again).
static int give_dir_owner_rights(int dirfd, const char *name) {
    static int (*orig_fchmodat)(int, const char *, mode_t, int) = NULL;
    if (!name || !*name) return 0;
    char parent[PATH_MAX];
    size_t len = strlen(name);
    if (len >= sizeof(parent)) return 0;
    memcpy(parent, name, len + 1);
    while (len > 1 && parent[len - 1] == '/') parent[--len] = '\0';
    char *slash = strrchr(parent, '/');
    if (!slash) {
        strcpy(parent, ".");
    } else if (slash == parent) {
        parent[1] = '\0';
    } else {
        *slash = '\0';
    }
    struct stat st;
    if (real_fstatat(dirfd, parent, &st, 0) != 0 || !S_ISDIR(st.st_mode)) return 0;
    if (__atomic_load_n(&g_app_uid, __ATOMIC_RELAXED) == (uid_t)-1) load_app_ids();
    if (st.st_uid != __atomic_load_n(&g_app_uid, __ATOMIC_RELAXED)) return 0;
    if ((st.st_mode & 0700) == 0700) return 0;
    if (!orig_fchmodat) orig_fchmodat = (int (*)(int, const char *, mode_t, int))dlsym(RTLD_NEXT, "fchmodat");
    return orig_fchmodat && orig_fchmodat(dirfd, parent, (st.st_mode | 0700) & 07777, 0) == 0;
}

// For the calls that were refused (EACCES): whether the directory of `name` was repaired, so that the call
// can be made again. errno stays what the call left when it was not.
static int refused_in_repaired_dir(int dirfd, const char *name) {
    if (errno != EACCES) return 0;
    int saved = errno;
    int fixed = give_dir_owner_rights(dirfd, name);
    if (!fixed) errno = saved;
    return fixed;
}

static int dlopen_preload_deps(const char *name, void *(*orig_dlopen)(const char *, int));
#if defined(__aarch64__)
static void cortex_raw_syscalls_after_dlopen(void); // bun_syscalls.c
#endif

// RTLD_DEEPBIND makes a library, and the libraries it brings along, look for a function in their
// own dependencies (libc) before the program's, which is before this hook: none of their calls
// would be seen. PHP loads every extension that way, so an extension's files were looked for in
// Android's tree and the memfd lock of its opcache was never reached (memfd_locks.c). Without the
// flag they are bound like any other library.
static int dlopen_flags_for_hook(int flags) {
#ifdef RTLD_DEEPBIND
    flags &= ~RTLD_DEEPBIND;
#endif
    return flags;
}

// Hook dlopen and dlmopen
void *dlopen(const char *filename, int flags) {
    static void *(*orig_dlopen)(const char *, int) = NULL;
    if (!orig_dlopen) orig_dlopen = (void *(*)(const char *, int))dlsym(RTLD_NEXT, "dlopen");
    if (!filename) return orig_dlopen ? orig_dlopen(NULL, flags) : NULL;
    if (!orig_dlopen) return NULL;

    char buf[PATH_MAX];
    const char *target = rewrite_path(filename, buf, sizeof(buf));
    if (target && strchr(target, '/')) target = hl_to_exec(target, buf);
    flags = dlopen_flags_for_hook(flags);
    void *handle = orig_dlopen(target, flags);
    if (!handle && !(flags & RTLD_NOLOAD)) {
        // Its dependencies, or theirs, may be in a RUNPATH, which ld.so looked for outside the rootfs
        // Asked again in any case: with what was loaded, or for dlerror() to have ld.so's own words
        // (the look for the dependencies replaced them)
        int saved = errno;
        dlopen_preload_deps(target, orig_dlopen);
        handle = orig_dlopen(target, flags);
        if (!handle) errno = saved;
    }
#if defined(__aarch64__)
    // The system calls of its own that a library just loaded makes map paths too (bun_syscalls.c)
    if (handle && !(flags & RTLD_NOLOAD)) cortex_raw_syscalls_after_dlopen();
#endif
    return handle;
}

void *dlmopen(Lmid_t lmid, const char *filename, int flags) {
    static void *(*orig_dlmopen)(Lmid_t, const char *, int) = NULL;
    if (!orig_dlmopen) orig_dlmopen = (void *(*)(Lmid_t, const char *, int))dlsym(RTLD_NEXT, "dlmopen");
    if (!filename) return orig_dlmopen ? orig_dlmopen(lmid, NULL, flags) : NULL;

    char buf[PATH_MAX];
    const char *target = rewrite_path(filename, buf, sizeof(buf));
    return orig_dlmopen ? orig_dlmopen(lmid, target, dlopen_flags_for_hook(flags)) : NULL;
}

// A memfd of this process opened again by its name in /proc (/proc/self/fd/N, /dev/fd/N, /dev/stdin):
// Android gives an app's memory files no "open" permission, so what always works on Linux is EACCES.
// Firefox's main process then used other shared memory than its child processes expect, and every tab
// crashed ("Shared memory PlatformHandle is not safe to map", #128). The descriptor is duplicated
// instead. It starts at the beginning, as a new one does, though the two share their position from
// then on. -1 (errno EACCES) for everything else, and for a program that needs a descriptor that
// cannot write: Chromium (161 and newer) makes a memfd, seals its size for good and opens it read-only,
// for the processes that may only read. It looks at the mode of what it got, in each of them: with a
// copy that can write it stopped at once (SIGTRAP, #134), refused it takes a file in /dev/shm.
static int reopen_refused_memfd(const char *target, int flags) {
    int fd = -1;
    const char *num = NULL;
    if (target && strncmp(target, "/proc/", 6) == 0) {
        const char *p = target + 6;
        if (strncmp(p, "self/fd/", 8) == 0) {
            num = p + 8;
        } else if (strncmp(p, "thread-self/fd/", 15) == 0) {
            num = p + 15;
        } else if (*p >= '1' && *p <= '9') {
            char *end = NULL;
            long pid = strtol(p, &end, 10);
            if (pid == (long)getpid() && strncmp(end, "/fd/", 4) == 0) num = end + 4;
        }
    } else if (target && strncmp(target, "/dev/fd/", 8) == 0) {
        num = target + 8;
    } else if (target && strncmp(target, "/dev/std", 8) == 0) {
        fd = strcmp(target + 8, "in") == 0 ? 0 : strcmp(target + 8, "out") == 0 ? 1 : strcmp(target + 8, "err") == 0 ? 2 : -1;
    }
    if (num && *num >= '0' && *num <= '9') {
        char *end = NULL;
        long n = strtol(num, &end, 10);
        if (*end == '\0' && n <= INT_MAX) fd = (int)n;
    }
    char link[64], name[16];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    if (fd < 0 || cortex_libc_syscall(SYS_readlinkat, AT_FDCWD, link, name, sizeof(name)) < 7 ||
        memcmp(name, "/memfd:", 7) != 0) {
        errno = EACCES;
        return -1;
    }
    // What the descriptor cannot do, the new one cannot do either
    int has = fcntl(fd, F_GETFL), want = flags & O_ACCMODE;
    if (has < 0 || ((has & O_ACCMODE) != O_RDWR && (has & O_ACCMODE) != want)) {
        errno = EACCES;
        return -1;
    }
    if (want == O_RDONLY && (has & O_ACCMODE) == O_RDWR) {
        // The seals are final and leave it writable. (Firefox seals its own after it opened them again.)
        int seals = fcntl(fd, F_GET_SEALS);
        if (seals >= 0 && (seals & F_SEAL_SEAL) && !(seals & (F_SEAL_WRITE | 0x10 /* F_SEAL_FUTURE_WRITE */))) {
            errno = EACCES;
            return -1;
        }
    }
    int copy = fcntl(fd, (flags & O_CLOEXEC) ? F_DUPFD_CLOEXEC : F_DUPFD, 0);
    if (copy < 0) return -1;
    if (want != O_RDONLY && (flags & O_TRUNC)) (void)!ftruncate(copy, 0);
    cortex_libc_syscall(SYS_lseek, copy, 0, SEEK_SET);
    return copy;
}

// Root reads and writes a file whatever its mode; the app only one its mode lets it. A file of the
// app that its mode closes to it (dpkg and cp keep 0444 and 0400 files as they are) is opened by
// root's programs by opening its mode for the moment it takes, and putting it back: cp over
// postgresql-common's 0444 apt configuration failed with "Permission denied".
static int open_as_root_after_refusal(int dirfd, const char *target, int flags, mode_t mode, int has_mode) {
    int memfd = reopen_refused_memfd(target, flags);
    if (memfd >= 0) return memfd;
    if (!target || ids_now()->e != 0) {
        errno = EACCES;
        return -1;
    }
    struct stat st;
    ids_load_app();
    if (ow_real_fstatat(dirfd, target, &st, 0) != 0 || st.st_uid != g_app_uid || !S_ISREG(st.st_mode)) {
        errno = EACCES;
        return -1;
    }
    mode_t need = 0;
    int acc = flags & O_ACCMODE;
    if (acc != O_WRONLY) need |= S_IRUSR;
    if (acc != O_RDONLY || (flags & O_TRUNC)) need |= S_IWUSR;
    if ((st.st_mode & need) == need) {
        errno = EACCES;
        return -1;
    }
    mode_t old = st.st_mode & 07777;
    if (syscall(SYS_fchmodat, dirfd, target, old | need, 0) != 0) {
        errno = EACCES;
        return -1;
    }
    int fd = has_mode ? (int)syscall(SYS_openat, dirfd, target, flags, mode) : (int)syscall(SYS_openat, dirfd, target, flags, 0);
    int saved_errno = errno;
    // Put the mode back on the file that was opened (the name may have been replaced since); only
    // when nothing was opened, through the name
    if (fd >= 0) syscall(SYS_fchmod, fd, old);
    else syscall(SYS_fchmodat, dirfd, target, old, 0);
    errno = saved_errno;
    return fd;
}

// Hook open
static int cortex_open(const char *pathname, int flags, mode_t mode) {
    static int (*orig_open)(const char *, int, ...) = NULL;
    if (!orig_open) orig_open = (int (*)(const char *, int, ...))cortex_next((void *)open, "open");
    init_cortex_hook();
    char exe_buf[PATH_MAX];
    if (is_proc_self_exe(pathname)) {
        if (g_real_exe[0] != '\0') {
            pathname = g_real_exe;
        } else {
            // the path as readlink() gives it, without a NUL at its end
            ssize_t exe_len = handle_proc_self_exe(exe_buf, sizeof(exe_buf) - 1);
            if (exe_len > 0) {
                exe_buf[exe_len] = '\0';
                pathname = exe_buf;
            }
        }
    }
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    const int is_home_name = path_is_home_at(AT_FDCWD, target);
    if (flags & O_TRUNC) target = hl_before_change(AT_FDCWD, target, flags & O_NOFOLLOW, buf);
    if (open_needs_mode(flags)) {
        int is_home = is_home_name;
        int is_new = (flags & O_CREAT) && ids_records_new_files() && ow_name_is_new(AT_FDCWD, target);
        int fd = orig_open(target, flags, mode);
        if (fd < 0 && (flags & O_CREAT) && refused_in_repaired_dir(AT_FDCWD, target)) fd = orig_open(target, flags, mode);
        if (fd < 0 && errno == EACCES) fd = open_as_root_after_refusal(AT_FDCWD, target, flags, mode, 1);
        if (!is_new) fd = hl_opened(fd, flags);
        if (fd >= 0) {
            home_fd_set(fd, is_home);
            if (is_new) ow_record_new_at(fd, NULL, 0);
        }
        return fd;
    }
    int is_home = is_home_name;
    int fd = orig_open(target, flags);
    if (fd < 0 && errno == EACCES) fd = open_as_root_after_refusal(AT_FDCWD, target, flags, 0, 0);
    fd = hl_opened(fd, flags);
    if (fd < 0 && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        fd = open_synthetic_proc_version(pathname, flags);
        is_home = 0;
    }
    fd = proc_file_presented(pathname, fd, flags);
    if (fd >= 0) home_fd_set(fd, is_home);
    return fd;
}

int open(const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (open_needs_mode(flags)) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
    }
    return CORTEX_KEEP_ERRNO(cortex_open(pathname, flags, mode));
}

// Hook openat
static int cortex_openat(int dirfd, const char *pathname, int flags, mode_t mode) {
    static int (*orig_openat)(int, const char *, int, ...) = NULL;
    if (!orig_openat) orig_openat = (int (*)(int, const char *, int, ...))cortex_next((void *)openat, "openat");
    init_cortex_hook();
    char exe_buf[PATH_MAX];
    if (is_proc_self_exe(pathname)) {
        if (g_real_exe[0] != '\0') {
            pathname = g_real_exe;
        } else {
            // the path as readlink() gives it, without a NUL at its end
            ssize_t exe_len = handle_proc_self_exe(exe_buf, sizeof(exe_buf) - 1);
            if (exe_len > 0) {
                exe_buf[exe_len] = '\0';
                pathname = exe_buf;
            }
        }
    }
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    const int is_home_name = path_is_home_at(dirfd, target);
    if (flags & O_TRUNC) target = hl_before_change(dirfd, target, flags & O_NOFOLLOW, buf);
    if (open_needs_mode(flags)) {
        int is_home = is_home_name;
        int is_new = (flags & O_CREAT) && ids_records_new_files() && ow_name_is_new(dirfd, target);
        int fd = orig_openat(dirfd, target, flags, mode);
        if (fd < 0 && (flags & O_CREAT) && refused_in_repaired_dir(dirfd, target)) fd = orig_openat(dirfd, target, flags, mode);
        if (fd < 0 && errno == EACCES) fd = open_as_root_after_refusal(dirfd, target, flags, mode, 1);
        if (!is_new) fd = hl_opened(fd, flags);
        if (fd >= 0) {
            home_fd_set(fd, is_home);
            if (is_new) ow_record_new_at(fd, NULL, 0);
        }
        return fd;
    }
    int is_home = is_home_name;
    int fd = orig_openat(dirfd, target, flags);
    if (fd < 0 && errno == EACCES) fd = open_as_root_after_refusal(dirfd, target, flags, 0, 0);
    fd = hl_opened(fd, flags);
    if (fd < 0 && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        fd = open_synthetic_proc_version(pathname, flags);
        is_home = 0;
    }
    if (fd >= 0 && pathname && (pathname[0] == '/' ? strncmp(pathname, "/proc/", 6) == 0 : (strstr(pathname, "status") != NULL || strstr(pathname, "auxv") != NULL))) {
        char pbuf[PATH_MAX];
        const char *pp = proc_at_path(dirfd, pathname, pbuf, sizeof(pbuf));
        if (pp) fd = proc_file_presented(pp, fd, flags);
    }
    if (fd >= 0) home_fd_set(fd, is_home);
    return fd;
}

int openat(int dirfd, const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (open_needs_mode(flags)) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
    }
    return CORTEX_KEEP_ERRNO(cortex_openat(dirfd, pathname, flags, mode));
}

// Hook creat
int creat(const char *pathname, mode_t mode) {
    return open(pathname, O_CREAT | O_WRONLY | O_TRUNC, mode);
}

// Fortified open variants used by GNU tar and other coreutils compiled with _FORTIFY_SOURCE=2/3
int __open_2(const char *pathname, int flags) {
    return open(pathname, flags);
}

int __openat_2(int dirfd, const char *pathname, int flags) {
    return openat(dirfd, pathname, flags);
}

// openat2/open_how local definition: avoids depending on <linux/openat2.h>,
// which old NDK/cross headers may lack. glibc 2.43+ declares openat2(const struct open_how *).
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 43))
typedef const struct open_how *cortex_open_how_arg_t;
#else
struct cortex_open_how {
    uint64_t flags;
    uint64_t mode;
    uint64_t resolve;
};
typedef struct cortex_open_how *cortex_open_how_arg_t;
#endif
#ifndef RESOLVE_BENEATH
#define RESOLVE_BENEATH 0x08
#endif
#ifndef __NR_openat2
#define __NR_openat2 437
#endif
#ifndef __NR_fchmodat2
#define __NR_fchmodat2 452
#endif

static long call_orig_syscall(long number, unsigned long a1, unsigned long a2, unsigned long a3, unsigned long a4, unsigned long a5, unsigned long a6) {
    static long (*orig_syscall)(long, unsigned long, unsigned long, unsigned long, unsigned long, unsigned long, unsigned long) = NULL;
    if (!orig_syscall) {
        orig_syscall = (long (*)(long, unsigned long, unsigned long, unsigned long, unsigned long, unsigned long, unsigned long))dlsym(RTLD_NEXT, "syscall");
    }
    return orig_syscall ? orig_syscall(number, a1, a2, a3, a4, a5, a6) : syscall(number, a1, a2, a3, a4, a5, a6);
}

// Hook openat2 (used by GNU tar 1.35+/gnulib for RESOLVE_BENEATH traversal).
// Rewrites absolute paths like openat, then delegates; on ENOSYS (kernels
// without openat2, e.g. Android < 5.6) emulates with plain openat instead of
// trusting every caller to implement the fallback itself.
static int cortex_openat2(int dirfd, const char *pathname, cortex_open_how_arg_t how, size_t usize) {
    static int (*orig_openat2)(int, const char *, cortex_open_how_arg_t, size_t) = NULL;
    if (!orig_openat2) orig_openat2 = (int (*)(int, const char *, cortex_open_how_arg_t, size_t))dlsym(RTLD_NEXT, "openat2");
    if (!pathname) {
        errno = EFAULT;
        return -1;
    }
    char exe_buf[PATH_MAX];
    if (is_proc_self_exe(pathname)) {
        if (g_real_exe[0] != '\0') {
            pathname = g_real_exe;
        } else {
            // the path as readlink() gives it, without a NUL at its end
            ssize_t exe_len = handle_proc_self_exe(exe_buf, sizeof(exe_buf) - 1);
            if (exe_len > 0) {
                exe_buf[exe_len] = '\0';
                pathname = exe_buf;
            }
        }
    }
    char buf[PATH_MAX];
    // With RESOLVE_IN_ROOT an absolute path is resolved beneath dirfd, not from "/": it is not the
    // rootfs's path and is left as it is.
    const int in_root = how && usize >= 24 && (how->resolve & 0x10 /* RESOLVE_IN_ROOT */);
    const char *target = (pathname[0] == '/' && !in_root) ? rewrite_path(pathname, buf, sizeof(buf)) : pathname;
    if (orig_openat2) {
        int ret = orig_openat2(dirfd, target, how, usize);
        if (ret < 0 && how && (how->flags & O_ACCMODE) == O_RDONLY &&
            !in_root && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
            return open_synthetic_proc_version(pathname, (int)(how->flags & 0xffffffffu));
        }
        if (ret >= 0 || errno != ENOSYS) return ret;
    }
#ifdef __NR_openat2
    long sret = call_orig_syscall(__NR_openat2, (unsigned long)dirfd, (unsigned long)target, (unsigned long)how, (unsigned long)usize, 0, 0);
    if (sret < 0 && how && (how->flags & O_ACCMODE) == O_RDONLY &&
        !in_root && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        return open_synthetic_proc_version(pathname, (int)(how->flags & 0xffffffffu));
    }
    if (sret >= 0 || errno != ENOSYS) {
        return (int)sret;
    }
#endif
    // The checks of the kernel's openat2 (struct open_how is 24 bytes since its first version)
    if (!how || usize < 24 || (how->flags >> 32) != 0 || (how->mode & ~(uint64_t)07777u) != 0 ||
        (how->mode != 0 && !open_needs_mode((int)how->flags))) {
        errno = EINVAL;
        return -1;
    }
    int flags = (int)(how->flags & 0xffffffffu);
    mode_t mode = (mode_t)(how->mode & 07777u);

    // RESOLVE_BENEATH, RESOLVE_NO_SYMLINKS and the other resolve flags restrict every component of
    // the path, which a plain openat() cannot do (a symlink in the middle would still be followed).
    // GNU tar 1.35 has no fallback of its own ("Cannot open: Function not implemented" for every
    // file it extracted on kernels before 5.6, #84): the path is walked one component at a time.
    if (how->resolve != 0) {
        return cortex_openat2_walk(dirfd, target, flags, mode, how->resolve);
    }

    if (open_needs_mode(flags)) {
        return openat(dirfd, target, flags, mode);
    }
    return openat(dirfd, target, flags);
}

// The other names of a shared file (shared_links.c); one that is cut off is asked about before
static int cortex_openat2_links(int dirfd, const char *pathname, cortex_open_how_arg_t how, size_t usize) {
    const int flags = how && usize >= 24 ? (int)(how->flags & 0xffffffffu) : 0;
    char buf[PATH_MAX];
    if ((flags & O_TRUNC) && pathname && how->resolve == 0) {
        const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
        const char *own = hl_before_change(dirfd, target, flags & O_NOFOLLOW, buf);
        if (own != target || own == buf) return cortex_openat2(dirfd, own, how, usize);
    }
    return hl_opened(cortex_openat2(dirfd, pathname, how, usize), flags);
}

int openat2(int dirfd, const char *pathname, cortex_open_how_arg_t how, size_t usize) {
    return CORTEX_KEEP_ERRNO(cortex_openat2_links(dirfd, pathname, how, usize));
}

// Hook fchmodat2 (used by GNU tar for lchmod-style symlink chmod).
// Delegates when the libc symbol exists, otherwise emulates: symlinks cannot
// be chmod'ed without kernel support, so skip them (return 0) like gnulib,
// and route everything else through fchmodat.
static int cortex_fchmodat2(int dirfd, const char *pathname, mode_t mode, int flags) {
    static int (*orig_fchmodat2)(int, const char *, mode_t, int) = NULL;
    if (!orig_fchmodat2) orig_fchmodat2 = (int (*)(int, const char *, mode_t, int))dlsym(RTLD_NEXT, "fchmodat2");
    if (!pathname) {
        errno = EFAULT;
        return -1;
    }
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    target = hl_before_attr(dirfd, target, flags & AT_SYMLINK_NOFOLLOW, mode, NULL, 0, buf);
    if (orig_fchmodat2) {
        int ret = orig_fchmodat2(dirfd, target, mode, flags);
        if (ret == 0 || errno != ENOSYS) return ret;
    }
    if ((flags & AT_SYMLINK_NOFOLLOW) != 0) {
        struct stat st;
        if (fstatat(dirfd, target, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode)) {
            return 0;
        }
    }
    return fchmodat(dirfd, target, mode, 0);
}

int fchmodat2(int dirfd, const char *pathname, mode_t mode, int flags) {
    return CORTEX_KEEP_ERRNO(cortex_fchmodat2(dirfd, pathname, mode, flags));
}


// Hook fopen
static FILE *cortex_fopen(const char *pathname, const char *mode) {
    static FILE *(*orig_fopen)(const char *, const char *) = NULL;
    if (!orig_fopen) orig_fopen = (FILE *(*)(const char *, const char *))cortex_next((void *)fopen, "fopen");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    const int is_home = path_is_home_at(AT_FDCWD, target);
    if (mode) target = mode[0] == 'r' && !strchr(mode, '+') ? hl_to_read(AT_FDCWD, target, 0, buf) : hl_before_change(AT_FDCWD, target, 0, buf);
    int is_new = mode && (mode[0] == 'w' || mode[0] == 'a') && ids_records_new_files() && ow_name_is_new(AT_FDCWD, target);
    if (mode && mode[0] == 'r' && !strchr(mode, '+') && (is_proc_status_path(pathname) || is_proc_auxv_path(pathname))) {
        // through open(), which gives the ids the process presents, and the program's own vector
        int sfd = open(pathname, O_RDONLY | (strchr(mode, 'e') ? O_CLOEXEC : 0));
        if (sfd < 0) return NULL;
        FILE *sf = fdopen(sfd, mode);
        if (!sf) close(sfd);
        return sf;
    }
    FILE *f = orig_fopen(target, mode);
    if (!f && errno == EACCES && mode) {
        // As open() does for root: fopen()'s own open is glibc's, so the descriptor is made here
        int flags = O_RDONLY;
        if (mode[0] == 'w') flags = O_WRONLY | O_CREAT | O_TRUNC;
        else if (mode[0] == 'a') flags = O_WRONLY | O_CREAT | O_APPEND;
        if (strchr(mode, '+')) flags = (flags & ~O_ACCMODE) | O_RDWR;
        int fd = open_as_root_after_refusal(AT_FDCWD, target, flags | O_CLOEXEC * (strchr(mode, 'e') != NULL), 0666, 1);
        if (fd >= 0) {
            f = fdopen(fd, mode);
            if (!f) close(fd);
        } else {
            errno = EACCES;
        }
    }
    if (!f && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        if (mode && (mode[0] != 'r' || strchr(mode, '+'))) {
            errno = EACCES;
        } else {
            int pfd = open_synthetic_proc_version(pathname, O_RDONLY | ((mode && strchr(mode, 'e')) ? O_CLOEXEC : 0));
            if (pfd >= 0) {
                f = fdopen(pfd, mode ? mode : "r");
                if (!f) close(pfd);
            }
        }
    }
    if (f) {
        home_fd_set(fileno(f), is_home);
        if (is_new) ow_record_new_at(fileno(f), NULL, 0);
    }
    return f;
}

FILE *fopen(const char *pathname, const char *mode) {
    return CORTEX_KEEP_ERRNO_PTR(cortex_fopen(pathname, mode));
}

// Hook freopen
FILE *freopen(const char *pathname, const char *mode, FILE *stream) {
    static FILE *(*orig_freopen)(const char *, const char *, FILE *) = NULL;
    if (!orig_freopen) orig_freopen = (FILE *(*)(const char *, const char *, FILE *))cortex_next((void *)freopen, "freopen");
    char buf[PATH_MAX];
    const char *target = pathname ? rewrite_path(pathname, buf, sizeof(buf)) : NULL;
    if (target && mode) target = mode[0] == 'r' && !strchr(mode, '+') ? hl_to_read(AT_FDCWD, target, 0, buf) : hl_before_change(AT_FDCWD, target, 0, buf);
    return orig_freopen(target, mode, stream);
}

// Hook write
ssize_t write(int fd, const void *buf, size_t count) {
    static ssize_t (*orig_write)(int, const void *, size_t) = NULL;
    if (!orig_write) orig_write = (ssize_t (*)(int, const void *, size_t))dlsym(RTLD_NEXT, "write");
    return orig_write ? orig_write(fd, buf, count) : -1;
}

// Hook mkstemp
int mkstemp(char *template) {
    static int (*orig_mkstemp)(char *) = NULL;
    if (!orig_mkstemp) orig_mkstemp = (int (*)(char *))cortex_next((void *)mkstemp, "mkstemp");
    if (!template) { errno = EINVAL; return -1; }

    char buf[PATH_MAX];
    const char *target = rewrite_path(template, buf, sizeof(buf));
    if (target == template) {
        { int nfd = orig_mkstemp ? orig_mkstemp(template) : -1; if (nfd >= 0) ow_record_new_at(nfd, NULL, 0); return nfd; }
    }

    char tmp_buf[PATH_MAX];
    strncpy(tmp_buf, target, sizeof(tmp_buf) - 1);
    tmp_buf[sizeof(tmp_buf) - 1] = '\0';

    int fd = orig_mkstemp ? orig_mkstemp(tmp_buf) : -1;
    if (fd >= 0) {
        ow_record_new_at(fd, NULL, 0);
        size_t orig_len = strlen(template);
        size_t tmp_len = strlen(tmp_buf);
        if (orig_len >= 6 && tmp_len >= 6) {
            memcpy(template + orig_len - 6, tmp_buf + tmp_len - 6, 6);
        }
    }
    return fd;
}

// Hook mkostemp
int mkostemp(char *template, int flags) {
    static int (*orig_mkostemp)(char *, int) = NULL;
    if (!orig_mkostemp) orig_mkostemp = (int (*)(char *, int))cortex_next((void *)mkostemp, "mkostemp");
    if (!template) { errno = EINVAL; return -1; }

    char buf[PATH_MAX];
    const char *target = rewrite_path(template, buf, sizeof(buf));
    if (target == template) {
        { int nfd = orig_mkostemp ? orig_mkostemp(template, flags) : -1; if (nfd >= 0) ow_record_new_at(nfd, NULL, 0); return nfd; }
    }

    char tmp_buf[PATH_MAX];
    strncpy(tmp_buf, target, sizeof(tmp_buf) - 1);
    tmp_buf[sizeof(tmp_buf) - 1] = '\0';

    int fd = orig_mkostemp ? orig_mkostemp(tmp_buf, flags) : -1;
    if (fd >= 0) {
        ow_record_new_at(fd, NULL, 0);
        size_t orig_len = strlen(template);
        size_t tmp_len = strlen(tmp_buf);
        if (orig_len >= 6 && tmp_len >= 6) {
            memcpy(template + orig_len - 6, tmp_buf + tmp_len - 6, 6);
        }
    }
    return fd;
}

// Hook mkstemps
int mkstemps(char *template, int suffixlen) {
    static int (*orig_mkstemps)(char *, int) = NULL;
    if (!orig_mkstemps) orig_mkstemps = (int (*)(char *, int))cortex_next((void *)mkstemps, "mkstemps");
    if (!template) { errno = EINVAL; return -1; }

    char buf[PATH_MAX];
    const char *target = rewrite_path(template, buf, sizeof(buf));
    if (target == template) {
        { int nfd = orig_mkstemps ? orig_mkstemps(template, suffixlen) : -1; if (nfd >= 0) ow_record_new_at(nfd, NULL, 0); return nfd; }
    }

    char tmp_buf[PATH_MAX];
    strncpy(tmp_buf, target, sizeof(tmp_buf) - 1);
    tmp_buf[sizeof(tmp_buf) - 1] = '\0';

    int fd = orig_mkstemps ? orig_mkstemps(tmp_buf, suffixlen) : -1;
    if (fd >= 0) {
        ow_record_new_at(fd, NULL, 0);
        size_t orig_len = strlen(template);
        size_t tmp_len = strlen(tmp_buf);
        if (orig_len >= (size_t)(suffixlen + 6) && tmp_len >= (size_t)(suffixlen + 6)) {
            memcpy(template + orig_len - suffixlen - 6, tmp_buf + tmp_len - suffixlen - 6, 6);
        }
    }
    return fd;
}

// Hook mkostemps
int mkostemps(char *template, int suffixlen, int flags) {
    static int (*orig_mkostemps)(char *, int, int) = NULL;
    if (!orig_mkostemps) orig_mkostemps = (int (*)(char *, int, int))cortex_next((void *)mkostemps, "mkostemps");
    if (!template) { errno = EINVAL; return -1; }

    char buf[PATH_MAX];
    const char *target = rewrite_path(template, buf, sizeof(buf));
    if (target == template) {
        { int nfd = orig_mkostemps ? orig_mkostemps(template, suffixlen, flags) : -1; if (nfd >= 0) ow_record_new_at(nfd, NULL, 0); return nfd; }
    }

    char tmp_buf[PATH_MAX];
    strncpy(tmp_buf, target, sizeof(tmp_buf) - 1);
    tmp_buf[sizeof(tmp_buf) - 1] = '\0';

    int fd = orig_mkostemps ? orig_mkostemps(tmp_buf, suffixlen, flags) : -1;
    if (fd >= 0) {
        ow_record_new_at(fd, NULL, 0);
        size_t orig_len = strlen(template);
        size_t tmp_len = strlen(tmp_buf);
        if (orig_len >= (size_t)(suffixlen + 6) && tmp_len >= (size_t)(suffixlen + 6)) {
            memcpy(template + orig_len - suffixlen - 6, tmp_buf + tmp_len - suffixlen - 6, 6);
        }
    }
    return fd;
}

// Hook mkdtemp
char *mkdtemp(char *template) {
    static char *(*orig_mkdtemp)(char *) = NULL;
    if (!orig_mkdtemp) orig_mkdtemp = (char *(*)(char *))dlsym(RTLD_NEXT, "mkdtemp");
    if (!template) { errno = EINVAL; return NULL; }

    char buf[PATH_MAX];
    const char *target = rewrite_path(template, buf, sizeof(buf));
    if (target == template) {
        return orig_mkdtemp ? orig_mkdtemp(template) : NULL;
    }

    char tmp_buf[PATH_MAX];
    strncpy(tmp_buf, target, sizeof(tmp_buf) - 1);
    tmp_buf[sizeof(tmp_buf) - 1] = '\0';

    char *res = orig_mkdtemp ? orig_mkdtemp(tmp_buf) : NULL;
    if (res) {
        size_t orig_len = strlen(template);
        size_t tmp_len = strlen(tmp_buf);
        if (orig_len >= 6 && tmp_len >= 6) {
            memcpy(template + orig_len - 6, tmp_buf + tmp_len - 6, 6);
        }
        return template;
    }
    return NULL;
}

// Hook tmpfile
FILE *tmpfile(void) {
    init_cortex_hook();
    char template_buf[PATH_MAX];
    if (g_cortex_root[0] != '\0') {
        snprintf(template_buf, sizeof(template_buf), "%s/tmp/tmpfile.XXXXXX", g_cortex_root);
    } else {
        snprintf(template_buf, sizeof(template_buf), "/tmp/tmpfile.XXXXXX");
    }
    int fd = mkstemp(template_buf);
    if (fd < 0) return NULL;
    unlink(template_buf);
    FILE *f = fdopen(fd, "w+b");
    if (!f) {
        int saved_errno = errno;
        close(fd);
        errno = saved_errno;
    }
    return f;
}

#ifndef __USE_FILE_OFFSET64
// Programs built with _LARGEFILE64_SOURCE call this name. With _FILE_OFFSET_BITS=64 (the 32-bit ARM
// build) the headers already export the definition above as tmpfile64.
FILE *tmpfile64(void) {
    return tmpfile();
}
#endif

// Hook opendir
DIR *opendir(const char *name) {
    static DIR *(*orig_opendir)(const char *) = NULL;
    if (!orig_opendir) orig_opendir = (DIR *(*)(const char *))dlsym(RTLD_NEXT, "opendir");
    char buf[PATH_MAX];
    const char *target = rewrite_path(name, buf, sizeof(buf));
    return orig_opendir(target);
}

// Hook stat
static int cortex_stat(const char *pathname, struct stat *statbuf) {
    static int (*orig_stat)(const char *, struct stat *) = NULL;
    if (!orig_stat) orig_stat = (int (*)(const char *, struct stat *))cortex_next((void *)stat, "stat");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    int ret = orig_stat ? orig_stat(target, statbuf) : -1;
    if (ret != 0 && errno == ENOENT) {
        char alt[PATH_MAX];
        const char *retry = usrmerge_retry_path(target, alt, sizeof(alt));
        if (retry) ret = orig_stat(retry, statbuf);
    }
    if (ret != 0 && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        fill_synthetic_proc_version_stat(pathname, statbuf);
        errno = 0;
        return 0;
    }
    if (ret == 0 && proc_present_owner(pathname, 1, &statbuf->st_uid, &statbuf->st_gid)) return ret;
    if (ret == 0) apply_named_stat_emulation(statbuf, path_is_home_at(AT_FDCWD, target), 1);
    return ret;
}

int stat(const char *pathname, struct stat *statbuf) {
    return CORTEX_KEEP_ERRNO(cortex_stat(pathname, statbuf));
}

// ---- the size lstat() reports for a link ---------------------------------------------------
// The size of a link is the length of its target, and the hook reports it as readlink() returns
// the target: rewritten. Finding that out read the link a second time, on every lstat() of a link
// that can be rewritten (those of /etc/alternatives, long absolute ones): ls -l, cp -a, tar and
// find did that for each of them. A link's target cannot change while the link exists (a new
// target is a new link), so the size is kept, by the link's inode, the time it was made, its own
// size and the path it was asked for by. No lock: each place has a sequence number that is odd
// while it is written, and a reader that sees it change takes nothing (a fork can happen at any
// moment, and a child must never wait for a lock that another thread held).
#define LINK_SIZE_SLOTS 128

static struct link_size_slot {
    uint32_t seq;
    uint64_t dev, ino, path_hash;
    int64_t ctime_sec;
    int64_t ctime_nsec;
    long long raw, size;
} g_link_sizes[LINK_SIZE_SLOTS];

static uint64_t link_path_hash(int dirfd, const char *path) {
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)(int64_t)dirfd; // FNV-1a
    for (const unsigned char *p = (const unsigned char *)path; p && *p; p++) h = (h ^ *p) * 1099511628211ULL;
    return h;
}

static struct link_size_slot *link_size_slot_for(const struct stat *st, uint64_t path_hash) {
    uint64_t mix = (uint64_t)st->st_ino * 0x9E3779B97F4A7C15ULL ^ path_hash;
    return &g_link_sizes[(mix >> 32) % LINK_SIZE_SLOTS];
}

#define LS_LOAD(field) __atomic_load_n(&slot->field, __ATOMIC_RELAXED)
#define LS_STORE(field, value) __atomic_store_n(&slot->field, (value), __ATOMIC_RELAXED)

// The size kept for this link, or -1
static long long link_size_cached(const struct stat *st, uint64_t path_hash) {
    struct link_size_slot *slot = link_size_slot_for(st, path_hash);
    uint32_t before = __atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE);
    if (before == 0 || (before & 1)) return -1;
    int match = LS_LOAD(dev) == (uint64_t)st->st_dev && LS_LOAD(ino) == (uint64_t)st->st_ino &&
                LS_LOAD(path_hash) == path_hash && LS_LOAD(ctime_sec) == (int64_t)st->st_ctim.tv_sec &&
                LS_LOAD(ctime_nsec) == (int64_t)st->st_ctim.tv_nsec && LS_LOAD(raw) == (long long)st->st_size;
    long long size = LS_LOAD(size);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&slot->seq, __ATOMIC_RELAXED) != before) return -1;
    return match ? size : -1;
}

static void link_size_keep(const struct stat *st, uint64_t path_hash, long long size) {
    struct link_size_slot *slot = link_size_slot_for(st, path_hash);
    uint32_t seq = __atomic_load_n(&slot->seq, __ATOMIC_RELAXED);
    // another thread writes it: this one is not kept
    if ((seq & 1) || !__atomic_compare_exchange_n(&slot->seq, &seq, seq + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    LS_STORE(dev, (uint64_t)st->st_dev);
    LS_STORE(ino, (uint64_t)st->st_ino);
    LS_STORE(path_hash, path_hash);
    LS_STORE(ctime_sec, (int64_t)st->st_ctim.tv_sec);
    LS_STORE(ctime_nsec, (int64_t)st->st_ctim.tv_nsec);
    LS_STORE(raw, (long long)st->st_size);
    LS_STORE(size, size);
    __atomic_store_n(&slot->seq, seq + 2, __ATOMIC_RELEASE);
}

// Whether the link is one of /proc's (fd/N, cwd, exe...): those point elsewhere while they stay the
// same inode (dup2() gives fd/N another file), so their size is never kept. Also when it was asked
// for by a path relative to a directory of /proc: by the device, which is /proc's.
static int link_is_procs(const struct stat *st, const char *target) {
    if (target && strncmp(target, "/proc/", 6) == 0) return 1;
    static uint64_t proc_dev; // device of /proc plus one, 0: not known yet
    uint64_t dev = __atomic_load_n(&proc_dev, __ATOMIC_RELAXED);
    if (dev == 0) {
        static int (*orig_lstat)(const char *, struct stat *) = NULL;
        if (!orig_lstat) orig_lstat = (int (*)(const char *, struct stat *))cortex_next((void *)lstat, "lstat");
        struct stat p;
        if (!orig_lstat || orig_lstat("/proc/self", &p) != 0) return 1; // not known: not kept
        dev = (uint64_t)p.st_dev + 1;
        __atomic_store_n(&proc_dev, dev, __ATOMIC_RELAXED);
    }
    return (uint64_t)st->st_dev + 1 == dev;
}

// statbuf (of a link at pathname, which dirfd and target reach) with the size of the rewritten target
static void link_size_as_read(int dirfd, const char *pathname, const char *target, struct stat *statbuf) {
    int keep = !link_is_procs(statbuf, target);
    uint64_t hash = link_path_hash(dirfd, pathname);
    long long kept = keep ? link_size_cached(statbuf, hash) : -1;
    if (kept >= 0) {
        statbuf->st_size = (off_t)kept;
        return;
    }
    static ssize_t (*orig_readlinkat)(int, const char *, char *, size_t) = NULL;
    if (!orig_readlinkat) orig_readlinkat = (ssize_t (*)(int, const char *, char *, size_t))dlsym(RTLD_NEXT, "readlinkat");
    char link_buf[PATH_MAX];
    ssize_t llen = orig_readlinkat ? orig_readlinkat(dirfd, target, link_buf, sizeof(link_buf) - 1) : -1;
    if (llen <= 0) return;
    ssize_t post_len = postprocess_readlink(pathname, link_buf, llen, sizeof(link_buf));
    if (post_len > 0) {
        if (keep) link_size_keep(statbuf, hash, (long long)post_len);
        statbuf->st_size = post_len;
    }
}

// Hook lstat
static int cortex_lstat(const char *pathname, struct stat *statbuf) {
    static int (*orig_lstat)(const char *, struct stat *) = NULL;
    if (!orig_lstat) orig_lstat = (int (*)(const char *, struct stat *))cortex_next((void *)lstat, "lstat");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    int ret = orig_lstat ? orig_lstat(target, statbuf) : -1;
    char alt[PATH_MAX];
    if (ret != 0 && errno == ENOENT) {
        const char *retry = usrmerge_retry_path(target, alt, sizeof(alt));
        if (retry) {
            ret = orig_lstat(retry, statbuf);
            if (ret == 0) target = retry;
        }
    }
    if (ret == 0 && statbuf && S_ISLNK(statbuf->st_mode) && g_cortex_root[0] != '\0' && target &&
        readlink_result_may_change(pathname, (long long)statbuf->st_size)) {
        link_size_as_read(AT_FDCWD, pathname, target, statbuf);
    }
    if (ret != 0 && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        fill_synthetic_proc_version_stat(pathname, statbuf);
        errno = 0;
        return 0;
    }
    if (ret == 0 && proc_present_owner(pathname, 0, &statbuf->st_uid, &statbuf->st_gid)) return ret;
    if (ret == 0) apply_named_stat_emulation(statbuf, path_is_home_at(AT_FDCWD, target), 1);
    return ret;
}

int lstat(const char *pathname, struct stat *statbuf) {
    return CORTEX_KEEP_ERRNO(cortex_lstat(pathname, statbuf));
}

// Hook fstatat
static int cortex_fstatat(int dirfd, const char *pathname, struct stat *statbuf, int flags) {
    static int (*orig_fstatat)(int, const char *, struct stat *, int) = NULL;
    if (!orig_fstatat) orig_fstatat = (int (*)(int, const char *, struct stat *, int))cortex_next((void *)fstatat, "fstatat");
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    int ret = orig_fstatat ? orig_fstatat(dirfd, target, statbuf, flags) : -1;
    char alt[PATH_MAX];
    if (ret != 0 && errno == ENOENT && pathname && pathname[0] == '/') {
        const char *retry = usrmerge_retry_path(target, alt, sizeof(alt));
        if (retry) {
            ret = orig_fstatat(dirfd, retry, statbuf, flags);
            if (ret == 0) target = retry;
        }
    }
    if (ret == 0 && statbuf && (flags & AT_SYMLINK_NOFOLLOW) && S_ISLNK(statbuf->st_mode) && g_cortex_root[0] != '\0' && target &&
        readlink_result_may_change(pathname, (long long)statbuf->st_size)) {
        link_size_as_read(dirfd, pathname, target, statbuf);
    }
    if (ret != 0 && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        fill_synthetic_proc_version_stat(pathname, statbuf);
        errno = 0;
        return 0;
    }
    if (ret == 0) ids_load_app();
    if (ret == 0 && statbuf->st_uid == __atomic_load_n(&g_app_uid, __ATOMIC_RELAXED)) {
        char pbuf[PATH_MAX];
        const char *pp = proc_name_worth_resolving(pathname)
                             ? proc_at_path(dirfd, pathname, pbuf, sizeof(pbuf)) : NULL;
        if (pp && proc_present_owner(pp, !(flags & AT_SYMLINK_NOFOLLOW), &statbuf->st_uid, &statbuf->st_gid)) return ret;
    }
    if (ret == 0) apply_named_stat_emulation(statbuf, path_is_home_at(dirfd, target), target && target[0] != '\0');
    return ret;
}

int fstatat(int dirfd, const char *pathname, struct stat *statbuf, int flags) {
    return CORTEX_KEEP_ERRNO(cortex_fstatat(dirfd, pathname, statbuf, flags));
}

// Hook fstat
int fstat(int fd, struct stat *statbuf) {
    static int (*orig_fstat)(int, struct stat *) = NULL;
    if (!orig_fstat) orig_fstat = (int (*)(int, struct stat *))cortex_next((void *)fstat, "fstat");
    int ret = orig_fstat ? orig_fstat(fd, statbuf) : -1;
    if (ret == 0) apply_stat_emulation_for(statbuf, home_fd_is(fd));
    return ret;
}

static int maybe_proc_version_stat(int ret, const char *pathname, void *statbuf, int entry_errno) {
    if (ret != 0 && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        fill_synthetic_proc_version_stat(pathname, (struct stat *)statbuf);
        errno = entry_errno;
        return 0;
    }
    return ret;
}

static void apply_named_stat64_emulation(struct stat64 *st, int is_home, int named) {
    if (!st) return;
#if defined(__LP64__)
    apply_named_stat_emulation((struct stat *)st, is_home, named);
#else
    (void)named;
    present_owner_ex(&st->st_uid, &st->st_gid, (uint64_t)st->st_dev, (uint64_t)st->st_ino,
                     is_home ? 1000 : 0, is_home ? 1000 : 0);
#endif
}

static void apply_stat64_emulation_for(struct stat64 *st, int is_home) {
    apply_named_stat64_emulation(st, is_home, 0);
}

// Glibc __xstat compatibility hooks
int __xstat(int ver, const char *pathname, struct stat *statbuf) {
    const int entry_errno = errno;
    static int (*orig___xstat)(int, const char *, struct stat *) = NULL;
    if (!orig___xstat) orig___xstat = (int (*)(int, const char *, struct stat *))dlsym(RTLD_NEXT, "__xstat");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    int ret = orig___xstat ? orig___xstat(ver, target, statbuf) : stat(target, statbuf);
    if (ret == 0 && statbuf) {
        const int saved_errno = errno;
        if (!proc_present_owner(pathname, 1, &statbuf->st_uid, &statbuf->st_gid))
            apply_named_stat_emulation(statbuf, path_is_home_at(AT_FDCWD, target), 1);
        errno = saved_errno;
        return ret;
    }
    return maybe_proc_version_stat(ret, pathname, statbuf, entry_errno);
}

int __xstat64(int ver, const char *pathname, struct stat64 *statbuf) {
    const int entry_errno = errno;
    static int (*orig___xstat64)(int, const char *, struct stat64 *) = NULL;
    if (!orig___xstat64) orig___xstat64 = (int (*)(int, const char *, struct stat64 *))dlsym(RTLD_NEXT, "__xstat64");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    int ret = orig___xstat64 ? orig___xstat64(ver, target, statbuf) : stat(target, (struct stat *)statbuf);
    if (ret == 0 && statbuf) {
        const int saved_errno = errno;
        if (!proc_present_owner(pathname, 1, &statbuf->st_uid, &statbuf->st_gid))
            apply_named_stat64_emulation(statbuf, path_is_home_at(AT_FDCWD, target), 1);
        errno = saved_errno;
        return ret;
    }
    return maybe_proc_version_stat(ret, pathname, statbuf, entry_errno);
}

int __lxstat(int ver, const char *pathname, struct stat *statbuf) {
    const int entry_errno = errno;
    static int (*orig___lxstat)(int, const char *, struct stat *) = NULL;
    if (!orig___lxstat) orig___lxstat = (int (*)(int, const char *, struct stat *))dlsym(RTLD_NEXT, "__lxstat");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    int ret = orig___lxstat ? orig___lxstat(ver, target, statbuf) : lstat(target, statbuf);
    if (ret == 0 && statbuf) {
        const int saved_errno = errno;
        if (!proc_present_owner(pathname, 0, &statbuf->st_uid, &statbuf->st_gid))
            apply_named_stat_emulation(statbuf, path_is_home_at(AT_FDCWD, target), 1);
        errno = saved_errno;
        return ret;
    }
    return maybe_proc_version_stat(ret, pathname, statbuf, entry_errno);
}

int __lxstat64(int ver, const char *pathname, struct stat64 *statbuf) {
    const int entry_errno = errno;
    static int (*orig___lxstat64)(int, const char *, struct stat64 *) = NULL;
    if (!orig___lxstat64) orig___lxstat64 = (int (*)(int, const char *, struct stat64 *))dlsym(RTLD_NEXT, "__lxstat64");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    int ret = orig___lxstat64 ? orig___lxstat64(ver, target, statbuf) : lstat(target, (struct stat *)statbuf);
    if (ret == 0 && statbuf) {
        const int saved_errno = errno;
        if (!proc_present_owner(pathname, 0, &statbuf->st_uid, &statbuf->st_gid))
            apply_named_stat64_emulation(statbuf, path_is_home_at(AT_FDCWD, target), 1);
        errno = saved_errno;
        return ret;
    }
    return maybe_proc_version_stat(ret, pathname, statbuf, entry_errno);
}

int __fxstat(int ver, int fd, struct stat *statbuf) {
    static int (*orig___fxstat)(int, int, struct stat *) = NULL;
    if (!orig___fxstat) orig___fxstat = (int (*)(int, int, struct stat *))dlsym(RTLD_NEXT, "__fxstat");
    int ret = orig___fxstat ? orig___fxstat(ver, fd, statbuf) : fstat(fd, statbuf);
    if (ret == 0 && statbuf) {
        const int saved_errno = errno;
        apply_stat_emulation_for(statbuf, home_fd_is(fd));
        errno = saved_errno;
    }
    return ret;
}

int __fxstat64(int ver, int fd, struct stat64 *statbuf) {
    static int (*orig___fxstat64)(int, int, struct stat64 *) = NULL;
    if (!orig___fxstat64) orig___fxstat64 = (int (*)(int, int, struct stat64 *))dlsym(RTLD_NEXT, "__fxstat64");
    int ret = orig___fxstat64 ? orig___fxstat64(ver, fd, statbuf) : fstat(fd, (struct stat *)statbuf);
    if (ret == 0 && statbuf) {
        const int saved_errno = errno;
        apply_stat64_emulation_for(statbuf, home_fd_is(fd));
        errno = saved_errno;
    }
    return ret;
}

int __fxstatat(int ver, int dirfd, const char *pathname, struct stat *statbuf, int flags) {
    const int entry_errno = errno;
    static int (*orig___fxstatat)(int, int, const char *, struct stat *, int) = NULL;
    if (!orig___fxstatat) orig___fxstatat = (int (*)(int, int, const char *, struct stat *, int))dlsym(RTLD_NEXT, "__fxstatat");
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    int ret = orig___fxstatat ? orig___fxstatat(ver, dirfd, target, statbuf, flags) : fstatat(dirfd, target, statbuf, flags);
    if (ret == 0 && statbuf) {
        const int saved_errno = errno;
        ids_load_app();
        int handled = 0;
        if (statbuf->st_uid == __atomic_load_n(&g_app_uid, __ATOMIC_RELAXED)) {
            char pbuf[PATH_MAX];
            const char *pp = proc_name_worth_resolving(pathname)
                                 ? proc_at_path(dirfd, pathname, pbuf, sizeof(pbuf)) : NULL;
            if (pp && proc_present_owner(pp, !(flags & AT_SYMLINK_NOFOLLOW), &statbuf->st_uid, &statbuf->st_gid))
                handled = 1;
        }
        if (!handled)
            apply_named_stat_emulation(statbuf, path_is_home_at(dirfd, target), target && target[0] != '\0');
        errno = saved_errno;
        return ret;
    }
    return maybe_proc_version_stat(ret, pathname, statbuf, entry_errno);
}

int __fxstatat64(int ver, int dirfd, const char *pathname, struct stat64 *statbuf, int flags) {
    const int entry_errno = errno;
    static int (*orig___fxstatat64)(int, int, const char *, struct stat64 *, int) = NULL;
    if (!orig___fxstatat64) orig___fxstatat64 = (int (*)(int, int, const char *, struct stat64 *, int))dlsym(RTLD_NEXT, "__fxstatat64");
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    int ret = orig___fxstatat64 ? orig___fxstatat64(ver, dirfd, target, statbuf, flags) : fstatat(dirfd, target, (struct stat *)statbuf, flags);
    if (ret == 0 && statbuf) {
        const int saved_errno = errno;
        ids_load_app();
        int handled = 0;
        if (statbuf->st_uid == __atomic_load_n(&g_app_uid, __ATOMIC_RELAXED)) {
            char pbuf[PATH_MAX];
            const char *pp = proc_name_worth_resolving(pathname)
                                 ? proc_at_path(dirfd, pathname, pbuf, sizeof(pbuf)) : NULL;
            if (pp && proc_present_owner(pp, !(flags & AT_SYMLINK_NOFOLLOW), &statbuf->st_uid, &statbuf->st_gid))
                handled = 1;
        }
        if (!handled)
            apply_named_stat64_emulation(statbuf, path_is_home_at(dirfd, target), target && target[0] != '\0');
        errno = saved_errno;
        return ret;
    }
    return maybe_proc_version_stat(ret, pathname, statbuf, entry_errno);
}

// Hook statx
static int cortex_statx(int dirfd, const char *pathname, int flags, unsigned int mask, struct statx *statxbuf) {
    // Rust's standard library asks whether statx exists by calling it with a NULL path and buffer
    // (EFAULT means it does). glibc's header declares both as nonnull, so the compiler would drop
    // the NULL check below and read the path: every Rust program (rg, rustc, cargo...) crashed.
    __asm__ volatile("" : "+r"(pathname), "+r"(statxbuf));
    static int (*orig_statx)(int, const char *, int, unsigned int, struct statx *) = NULL;
    if (!orig_statx) orig_statx = (int (*)(int, const char *, int, unsigned int, struct statx *))dlsym(RTLD_NEXT, "statx");
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    int ret = orig_statx ? orig_statx(dirfd, target, flags, mask, statxbuf) : -1;
    const int is_home = ret == 0 && path_is_home_at(dirfd, target);
    if (ret == 0 && statxbuf && target && target[0] != '\0' && hl_shared_any() &&
        (!(statxbuf->stx_mask & STATX_TYPE) || S_ISREG(statxbuf->stx_mode))) {
        // A copy whose names have a file of their own (shared_links.c)
        const char *own = hl_to_read(dirfd, target, flags & AT_SYMLINK_NOFOLLOW, buf);
        struct statx sx;
        if (own[0] == '/' && orig_statx(AT_FDCWD, own, flags, mask, &sx) == 0) {
            *statxbuf = sx;
            target = own;
        }
    }
    if (ret != 0 && is_proc_version_fallback_err(errno) && is_proc_version_path(pathname)) {
        fill_synthetic_proc_version_statx(pathname, statxbuf);
        errno = 0;
        return 0;
    }
    // The file as the kernel names it, before an emulated link changes its inode number: the key of
    // a recorded owner
    uint64_t ow_dev = 0, ow_ino = 0;
    if (ret == 0 && statxbuf && ow_maybe_any()) {
        ow_dev = (uint64_t)makedev(statxbuf->stx_dev_major, statxbuf->stx_dev_minor);
        if (statxbuf->stx_mask & STATX_INO) {
            ow_ino = statxbuf->stx_ino;
        } else {
            int saved_errno = errno;
            struct stat st;
            if (ow_real_fstatat(dirfd, target, &st, flags & (AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH | AT_NO_AUTOMOUNT)) == 0) {
                ow_dev = (uint64_t)st.st_dev;
                ow_ino = (uint64_t)st.st_ino;
            }
            errno = saved_errno;
        }
    }
    if (ret == 0 && statxbuf && hardlinks_maybe_any()) {
        const unsigned int needed = STATX_TYPE | STATX_INO | STATX_NLINK | STATX_MTIME;
        struct statx full;
        const struct statx *sx = statxbuf;
        if ((statxbuf->stx_mask & needed) != needed) {
            // The caller asked for less ("stat -c %h" for the link count only): what an emulated
            // link is recognized by
            int saved_errno = errno;
            sx = orig_statx(dirfd, target, flags, needed, &full) == 0 && (full.stx_mask & needed) == needed ? &full : NULL;
            errno = saved_errno;
        }
        if (sx) {
            struct stat st;
            memset(&st, 0, sizeof(st));
            st.st_dev = makedev(sx->stx_dev_major, sx->stx_dev_minor);
            st.st_ino = sx->stx_ino;
            st.st_mode = sx->stx_mode;
            st.st_nlink = sx->stx_nlink;
            st.st_mtim.tv_sec = sx->stx_mtime.tv_sec;
            st.st_mtim.tv_nsec = sx->stx_mtime.tv_nsec;
            apply_emulated_hardlink(&st);
            if (st.st_ino != sx->stx_ino || st.st_nlink != sx->stx_nlink) {
                statxbuf->stx_ino = st.st_ino;
                statxbuf->stx_nlink = st.st_nlink;
                statxbuf->stx_mask |= STATX_INO | STATX_NLINK;
            }
        }
    }
    if (ret == 0) ids_load_app();
    if (ret == 0 && statxbuf && (statxbuf->stx_mask & STATX_UID) && statxbuf->stx_uid == (uint32_t)__atomic_load_n(&g_app_uid, __ATOMIC_RELAXED)) {
        char pbuf[PATH_MAX];
        uid_t pu = (uid_t)statxbuf->stx_uid;
        gid_t pg = (gid_t)statxbuf->stx_gid;
        const char *pp = proc_name_worth_resolving(pathname)
                             ? proc_at_path(dirfd, pathname, pbuf, sizeof(pbuf)) : NULL;
        if (pp && proc_present_owner(pp, !(flags & AT_SYMLINK_NOFOLLOW), &pu, &pg)) {
            statxbuf->stx_uid = (uint32_t)pu;
            if (statxbuf->stx_mask & STATX_GID) statxbuf->stx_gid = (uint32_t)pg;
            return ret;
        }
    }
    if (ret == 0 && statxbuf) {
        uid_t uid = (uid_t)statxbuf->stx_uid;
        gid_t gid = (gid_t)statxbuf->stx_gid;
        present_owner_ex((statxbuf->stx_mask & STATX_UID) ? &uid : NULL,
                         (statxbuf->stx_mask & STATX_GID) ? &gid : NULL,
                         ow_dev, ow_ino, is_home ? 1000 : 0, is_home ? 1000 : 0);
        statxbuf->stx_uid = (uint32_t)uid;
        statxbuf->stx_gid = (uint32_t)gid;
    }
    return ret;
}

int statx(int dirfd, const char *pathname, int flags, unsigned int mask, struct statx *statxbuf) {
    return CORTEX_KEEP_ERRNO(cortex_statx(dirfd, pathname, flags, mask, statxbuf));
}

#endif /* !CORTEX_HOST_TEST */
