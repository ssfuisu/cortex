// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// System V shared memory (shmget, shmat, shmdt, shmctl). Android's seccomp filter blocks these system
// calls for apps (the SIGSYS handler turns them into ENOSYS), but X uses them: a program draws an image
// into a segment and the X server reads it from there (the MIT-SHM extension), and Qt, GTK and SDL
// programs expect it. The segments are files of their own in /tmp/.cortex-sysv-shm of the rootfs,
// which every process of the app can open and map:
//
//   id-N    the segment's description: "PID KEY MODE SIZE" (who made it, its key, its rights, its size)
//   seg-N   its memory (a file of SIZE bytes, mapped MAP_SHARED)
//   key-K   for a segment with a key: the N it belongs to (K in hex)
//
// N is chosen at random and claimed with O_EXCL, so processes never pick the same one. IPC_RMID
// takes the key away at once and marks the segment removed; programs that attached it keep their
// mapping, and it can still be attached for SHM_RMID_GRACE seconds (Linux allows it while anyone has
// it attached; X programs mark a segment removed right after asking the X server to attach it).
// Removed segments past that time, and those of processes that ended without removing theirs, are
// deleted by the next shmget() that creates one.

#ifndef CORTEX_HOST_TEST

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#ifndef SHM_REMAP
#define SHM_REMAP 040000
#endif

#define SHM_DIR "/tmp/.cortex-sysv-shm"
#define SHM_MAX_ATTACH 512

struct shm_meta {
    int pid;
    long key;
    unsigned mode;
    size_t size;
    long removed; // when IPC_RMID marked it (seconds), 0 while it is not
};

// A segment marked with IPC_RMID can still be attached for this long. On Linux it can be attached as
// long as anyone has it attached, and X programs count on that: GTK and cairo create a segment, send
// the X server ShmAttach and mark the segment removed at once, before the server has attached it (it
// then answered BadAccess and XFCE did not start). The time can be changed for tests with
// CORTEX_SHM_RMID_GRACE (seconds).
#define SHM_RMID_GRACE 30

static long shm_rmid_grace(void) {
    const char *v = getenv("CORTEX_SHM_RMID_GRACE");
    return v && *v ? atol(v) : SHM_RMID_GRACE;
}

// Seconds since boot, for the grace period: the same in every process and not moved by a change of
// the wall clock. Never 0 (0 means "not removed" in the metadata).
static long shm_clock(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0 && clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 1;
    return ts.tv_sec > 0 ? (long)ts.tv_sec : 1;
}

// Whether the grace period of a segment removed at the time `removed` is over. A time ahead of the
// clock was written before a reboot: it is over.
static int shm_grace_over(long removed) {
    long now = shm_clock();
    return now < removed || now - removed >= shm_rmid_grace();
}

struct shm_attach {
    void *addr;
    size_t size;
    int id;
};

static struct shm_attach g_shm_attach[SHM_MAX_ATTACH];
static pthread_mutex_t g_shm_lock = PTHREAD_MUTEX_INITIALIZER;

// root + /tmp/.cortex-sysv-shm[/name]
static int shm_path(char *out, size_t outsz, const char *name) {
    int n = snprintf(out, outsz, "%s%s%s%s", g_cortex_root, SHM_DIR, name ? "/" : "", name ? name : "");
    return n > 0 && (size_t)n < outsz ? 0 : -1;
}

static int shm_open_file(const char *name, int flags, unsigned mode) {
    char path[PATH_MAX];
    if (shm_path(path, sizeof(path), name) != 0) return -1;
    return (int)syscall(SYS_openat, AT_FDCWD, path, flags | O_CLOEXEC, mode);
}

static void shm_unlink_file(const char *name) {
    char path[PATH_MAX];
    if (shm_path(path, sizeof(path), name) == 0) syscall(SYS_unlinkat, AT_FDCWD, path, 0);
}

static int shm_ensure_dir(void) {
    char path[PATH_MAX];
    if (shm_path(path, sizeof(path), NULL) != 0) return -1;
    if (syscall(SYS_mkdirat, AT_FDCWD, path, 0700) == 0 || errno == EEXIST) return 0;
    // /tmp of the rootfs missing too (a rootfs being set up)
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s/tmp", g_cortex_root);
    syscall(SYS_mkdirat, AT_FDCWD, tmp, 01777);
    return (syscall(SYS_mkdirat, AT_FDCWD, path, 0700) == 0 || errno == EEXIST) ? 0 : -1;
}

static int shm_read_small(const char *name, char *buf, size_t bufsz) {
    int fd = shm_open_file(name, O_RDONLY, 0);
    if (fd < 0) return -1;
    ssize_t n = (ssize_t)syscall(SYS_read, fd, buf, bufsz - 1);
    syscall(SYS_close, fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

// The description of segment `id`; waits a moment for one being written. 0, or -1 (errno EINVAL).
static int shm_read_meta(int id, struct shm_meta *meta) {
    char name[32], text[128];
    snprintf(name, sizeof(name), "id-%d", id);
    for (int attempt = 0; attempt < 50; attempt++) {
        int n = shm_read_small(name, text, sizeof(text));
        if (n < 0) break;
        unsigned long size = 0;
        meta->removed = 0;
        if (n > 0 && sscanf(text, "%d %lx %o %lu %ld", &meta->pid, &meta->key, &meta->mode, &size, &meta->removed) >= 4) {
            meta->size = (size_t)size;
            return 0;
        }
        struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }
    errno = EINVAL;
    return -1;
}

static int shm_process_alive(int pid) {
    return pid > 0 && (kill(pid, 0) == 0 || errno == EPERM);
}

static void shm_remove(int id, long key) {
    char name[32];
    if (key != IPC_PRIVATE) {
        // only when the key still names this segment
        char text[32];
        snprintf(name, sizeof(name), "key-%lx", key);
        if (shm_read_small(name, text, sizeof(text)) > 0 && atoi(text) == id) shm_unlink_file(name);
    }
    snprintf(name, sizeof(name), "seg-%d", id);
    shm_unlink_file(name);
    snprintf(name, sizeof(name), "id-%d", id);
    shm_unlink_file(name);
}

// Deletes the segments whose process has ended (a segment being written has no description yet and is
// left alone).
static void shm_collect(void) {
    char path[PATH_MAX];
    if (shm_path(path, sizeof(path), NULL) != 0) return;
    int dfd = (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return;
    char dents[4096];
    int dead[64];
    int ndead = 0;
    for (;;) {
        long n = syscall(SYS_getdents64, dfd, dents, sizeof(dents));
        if (n <= 0) break;
        for (long at = 0; at < n;) {
            unsigned short reclen;
            memcpy(&reclen, dents + at + 16, sizeof(reclen));
            if (reclen == 0) break;
            const char *entry = dents + at + 19;
            if (strncmp(entry, "id-", 3) == 0 && ndead < 64) {
                int id = atoi(entry + 3);
                char text[128];
                struct shm_meta meta;
                unsigned long size = 0;
                meta.removed = 0;
                if (shm_read_small(entry, text, sizeof(text)) > 0 &&
                    sscanf(text, "%d %lx %o %lu %ld", &meta.pid, &meta.key, &meta.mode, &size, &meta.removed) >= 3 &&
                    (!shm_process_alive(meta.pid) || (meta.removed && shm_grace_over(meta.removed)))) {
                    dead[ndead++] = id;
                }
            } else if (strncmp(entry, "new-", 4) == 0) {
                // a description a process was writing when it ended: new-ID-PID-N
                const char *pid_at = strchr(entry + 4, '-');
                if (pid_at && !shm_process_alive(atoi(pid_at + 1))) shm_unlink_file(entry);
            }
            at += reclen;
        }
    }
    syscall(SYS_close, dfd);
    for (int i = 0; i < ndead; i++) {
        struct shm_meta meta;
        if (shm_read_meta(dead[i], &meta) == 0) shm_remove(dead[i], meta.key);
    }
}

// A new segment: claims an id, makes its memory, then writes its description. Returns the id or -1.
static int shm_create(long key, size_t size, unsigned mode) {
    // a different sequence of ids for every call, also within one second and one process
    static unsigned calls = 0;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    unsigned seed = (unsigned)getpid() * 2654435761u ^ (unsigned)now.tv_nsec ^ (unsigned)now.tv_sec * 40503u ^
                    __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED) * 0x9e3779b9u;
    for (int attempt = 0; attempt < 64; attempt++) {
        seed = seed * 1103515245u + 12345u;
        int id = (int)((seed >> 1) & 0x3fffffff);
        if (id == 0) continue;
        char name[32];
        snprintf(name, sizeof(name), "id-%d", id);
        int meta_fd = shm_open_file(name, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (meta_fd < 0) {
            if (errno == EEXIST) continue;
            return -1;
        }
        snprintf(name, sizeof(name), "seg-%d", id);
        int seg_fd = shm_open_file(name, O_RDWR | O_CREAT | O_TRUNC, 0600);
        long page = sysconf(_SC_PAGESIZE);
        if (page <= 0) page = 4096;
        if (size > (size_t)INTPTR_MAX - (size_t)page) {
            // no file (and no mapping) can be that large
            syscall(SYS_close, meta_fd);
            shm_remove(id, IPC_PRIVATE);
            errno = EINVAL;
            return -1;
        }
        size_t rounded = (size + (size_t)page - 1) / (size_t)page * (size_t)page;
        if (seg_fd < 0 || ftruncate(seg_fd, (off_t)rounded) != 0) {
            int saved = errno;
            if (seg_fd >= 0) syscall(SYS_close, seg_fd);
            syscall(SYS_close, meta_fd);
            shm_remove(id, IPC_PRIVATE);
            errno = saved == EFBIG ? EINVAL : (saved ? saved : ENOMEM);
            return -1;
        }
        syscall(SYS_close, seg_fd);
        char text[128];
        int len = snprintf(text, sizeof(text), "%d %lx %o %lu\n", getpid(), key, mode & 0777, (unsigned long)size);
        ssize_t written = (ssize_t)syscall(SYS_write, meta_fd, text, (size_t)len);
        syscall(SYS_close, meta_fd);
        if (written != len) {
            shm_remove(id, IPC_PRIVATE);
            errno = ENOSPC;
            return -1;
        }
        return id;
    }
    errno = ENOSPC;
    return -1;
}

// Writes `text` to the file `name` at once: into "new-ID-PID-N" first, then renamed over it
// (`exclusive`: only when `name` does not exist yet, else -1 with EEXIST). Readers see the old file or
// the whole new one. The temporary name is the writer's own: two processes that marked a segment
// with IPC_RMID at once wrote the same "new-ID", one rename took the other's file, and the other then
// removed the segment at once (an X client could no longer attach the image it had just made).
static int shm_publish(const char *name, int id, const char *text, size_t len, int exclusive) {
    static unsigned g_publish_seq;
    char tmp_name[64], tmp[PATH_MAX], path[PATH_MAX];
    snprintf(tmp_name, sizeof(tmp_name), "new-%d-%ld-%u", id, (long)syscall(SYS_getpid),
             __atomic_add_fetch(&g_publish_seq, 1, __ATOMIC_RELAXED));
    if (shm_path(tmp, sizeof(tmp), tmp_name) != 0 || shm_path(path, sizeof(path), name) != 0) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = (int)syscall(SYS_openat, AT_FDCWD, tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    ssize_t written = (ssize_t)syscall(SYS_write, fd, text, len);
    syscall(SYS_close, fd);
    if (written != (ssize_t)len) {
        syscall(SYS_unlinkat, AT_FDCWD, tmp, 0);
        errno = ENOSPC;
        return -1;
    }
    long rc;
    if (exclusive) {
        rc = syscall(SYS_renameat2, AT_FDCWD, tmp, AT_FDCWD, path, 1 /* RENAME_NOREPLACE */);
        if (rc != 0 && (errno == ENOSYS || errno == EINVAL)) {
            // a kernel or file system without RENAME_NOREPLACE: claim the name, then write it
            int kfd = (int)syscall(SYS_openat, AT_FDCWD, path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            syscall(SYS_unlinkat, AT_FDCWD, tmp, 0);
            if (kfd < 0) return -1;
            written = (ssize_t)syscall(SYS_write, kfd, text, len);
            syscall(SYS_close, kfd);
            if (written == (ssize_t)len) return 0;
            syscall(SYS_unlinkat, AT_FDCWD, path, 0);
            errno = ENOSPC;
            return -1;
        }
    } else {
        rc = syscall(SYS_renameat2, AT_FDCWD, tmp, AT_FDCWD, path, 0);
#ifdef SYS_renameat
        if (rc != 0 && errno == ENOSYS) rc = syscall(SYS_renameat, AT_FDCWD, tmp, AT_FDCWD, path);
#endif
    }
    if (rc != 0) {
        int saved = errno;
        syscall(SYS_unlinkat, AT_FDCWD, tmp, 0);
        errno = saved;
        return -1;
    }
    return 0;
}

int shmget(key_t key, size_t size, int shmflg) {
    init_cortex_hook();
    if (g_cortex_root[0] == '\0') {
        errno = ENOSYS;
        return -1;
    }
    if (shm_ensure_dir() != 0) return -1;
    if (shmflg & IPC_CREAT) shm_collect();
    if (key == IPC_PRIVATE) {
        if (size == 0) {
            errno = EINVAL;
            return -1;
        }
        return shm_create(IPC_PRIVATE, size, (unsigned)shmflg);
    }
    char key_name[32];
    snprintf(key_name, sizeof(key_name), "key-%lx", (long)key);
    for (int attempt = 0; attempt < 8; attempt++) {
        char text[32];
        if (shm_read_small(key_name, text, sizeof(text)) > 0) {
            int id = atoi(text);
            struct shm_meta meta;
            if (id > 0 && shm_read_meta(id, &meta) == 0) {
                if ((shmflg & IPC_CREAT) && (shmflg & IPC_EXCL)) {
                    errno = EEXIST;
                    return -1;
                }
                if (size > meta.size) {
                    errno = EINVAL;
                    return -1;
                }
                return id;
            }
            shm_unlink_file(key_name); // names a segment that is gone
        }
        if (!(shmflg & IPC_CREAT)) {
            errno = ENOENT;
            return -1;
        }
        if (size == 0) {
            errno = EINVAL;
            return -1;
        }
        int id = shm_create((long)key, size, (unsigned)shmflg);
        if (id < 0) return -1;
        // The key file appears with its id in it, never empty: written under a name of its own, then
        // renamed to the key's name unless another process made the key's segment meanwhile
        int len = snprintf(text, sizeof(text), "%d\n", id);
        int published = shm_publish(key_name, id, text, (size_t)len, 1);
        if (published == 0) return id;
        int saved = errno;
        shm_remove(id, IPC_PRIVATE);
        if (saved != EEXIST) {
            errno = saved;
            return -1;
        }
        // another process made the key's segment at the same time: use that one
    }
    errno = EAGAIN;
    return -1;
}

void *shmat(int shmid, const void *shmaddr, int shmflg) {
    init_cortex_hook();
    struct shm_meta meta;
    if (g_cortex_root[0] == '\0' || shm_read_meta(shmid, &meta) != 0) {
        errno = EINVAL;
        return (void *)-1;
    }
    int readonly = (shmflg & SHM_RDONLY) != 0;
    char name[32];
    snprintf(name, sizeof(name), "seg-%d", shmid);
    int fd = shm_open_file(name, readonly ? O_RDONLY : O_RDWR, 0);
    if (fd < 0) {
        errno = EINVAL;
        return (void *)-1;
    }
    void *want = (void *)shmaddr;
    int flags = MAP_SHARED;
    if (want) {
        if (shmflg & SHM_RND) want = (void *)((uintptr_t)want & ~((uintptr_t)SHMLBA - 1));
        else if ((uintptr_t)want & ((uintptr_t)sysconf(_SC_PAGESIZE) - 1)) {
            syscall(SYS_close, fd);
            errno = EINVAL;
            return (void *)-1;
        }
        // an address in use is replaced only with SHM_REMAP, as on Linux (MAP_FIXED_NOREPLACE: a kernel
        // older than 4.17 takes it as a hint, which the check below catches)
        flags |= (shmflg & SHM_REMAP) ? MAP_FIXED : MAP_FIXED_NOREPLACE;
    }
    // a place in the table first, so that every attach can be detached
    int slot = -1;
    pthread_mutex_lock(&g_shm_lock);
    for (int i = 0; i < SHM_MAX_ATTACH; i++) {
        if (!g_shm_attach[i].addr && !g_shm_attach[i].size) {
            g_shm_attach[i].size = 1; // reserved
            slot = i;
            break;
        }
    }
    pthread_mutex_unlock(&g_shm_lock);
    if (slot < 0) {
        syscall(SYS_close, fd);
        errno = EMFILE;
        return (void *)-1;
    }
    void *addr = mmap(want, meta.size, readonly ? PROT_READ : (PROT_READ | PROT_WRITE), flags, fd, 0);
    int saved = errno;
    syscall(SYS_close, fd);
    if (addr != MAP_FAILED && want && addr != want) {
        munmap(addr, meta.size);
        addr = MAP_FAILED;
        saved = EINVAL;
    }
    pthread_mutex_lock(&g_shm_lock);
    if (addr == MAP_FAILED) {
        g_shm_attach[slot].size = 0;
    } else {
        g_shm_attach[slot].addr = addr;
        g_shm_attach[slot].size = meta.size;
        g_shm_attach[slot].id = shmid;
    }
    pthread_mutex_unlock(&g_shm_lock);
    if (addr == MAP_FAILED) {
        errno = saved == ENOMEM ? ENOMEM : EINVAL;
        return (void *)-1;
    }
    return addr;
}

int shmdt(const void *shmaddr) {
    pthread_mutex_lock(&g_shm_lock);
    for (int i = 0; i < SHM_MAX_ATTACH; i++) {
        if (g_shm_attach[i].addr && g_shm_attach[i].addr == shmaddr) {
            void *addr = g_shm_attach[i].addr;
            size_t size = g_shm_attach[i].size;
            g_shm_attach[i].addr = NULL;
            g_shm_attach[i].size = 0;
            pthread_mutex_unlock(&g_shm_lock);
            munmap(addr, size);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_shm_lock);
    errno = EINVAL;
    return -1;
}

static int shm_attached_here(int id) {
    int count = 0;
    pthread_mutex_lock(&g_shm_lock);
    for (int i = 0; i < SHM_MAX_ATTACH; i++) {
        if (g_shm_attach[i].addr && g_shm_attach[i].id == id) count++;
    }
    pthread_mutex_unlock(&g_shm_lock);
    return count;
}

int shmctl(int shmid, int cmd, struct shmid_ds *buf) {
    init_cortex_hook();
    if (g_cortex_root[0] == '\0') {
        errno = ENOSYS;
        return -1;
    }
    switch (cmd) {
    case IPC_INFO:
    case SHM_INFO:
        if (buf) {
            // the caller's buffer is the structure of the command (struct shminfo or struct shm_info)
            memset(buf, 0, cmd == IPC_INFO ? sizeof(struct shminfo) : sizeof(struct shm_info));
            if (cmd == IPC_INFO) {
                struct shminfo *info = (struct shminfo *)buf;
                info->shmmax = sizeof(unsigned long) > 4 ? (unsigned long)1 << 40 : 0x7fffffffUL;
                info->shmmin = 1;
                info->shmmni = 4096;
                info->shmseg = 4096;
                info->shmall = (unsigned long)1 << 30;
            }
        }
        return 0;
    case SHM_LOCK:
    case SHM_UNLOCK:
        return 0;
    default:
        break;
    }
    struct shm_meta meta;
    if (shm_read_meta(shmid, &meta) != 0) {
        errno = EINVAL;
        return -1;
    }
    switch (cmd) {
    case IPC_STAT:
    case SHM_STAT:
    case SHM_STAT_ANY:
        if (!buf) {
            errno = EFAULT;
            return -1;
        }
        memset(buf, 0, sizeof(*buf));
        buf->shm_perm.__key = meta.removed ? IPC_PRIVATE : (key_t)meta.key;
        // The owner's rights for everyone of the app: X compares the uid of its client with the owner's,
        // and the two can differ in Cortex (root emulated for one, not the other)
        unsigned owner = meta.mode & 0600;
        buf->shm_perm.mode = (unsigned short)(owner | (owner >> 3) | (owner >> 6) | (meta.removed ? 01000 /* SHM_DEST */ : 0));
        buf->shm_perm.uid = buf->shm_perm.cuid = geteuid();
        buf->shm_perm.gid = buf->shm_perm.cgid = getegid();
        buf->shm_segsz = meta.size;
        buf->shm_cpid = meta.pid;
        buf->shm_lpid = getpid();
        buf->shm_nattch = (shmatt_t)(shm_attached_here(shmid) + (meta.pid != getpid() ? 1 : 0));
        buf->shm_ctime = time(NULL);
        return cmd == IPC_STAT ? 0 : shmid;
    case IPC_SET: {
        if (!buf) {
            errno = EFAULT;
            return -1;
        }
        // the new rights are kept (owner and group stay the app's: there is no other user to give it to)
        char name[32], text[128];
        snprintf(name, sizeof(name), "id-%d", shmid);
        int len = snprintf(text, sizeof(text), "%d %lx %o %lu %ld\n", meta.pid, meta.key, buf->shm_perm.mode & 0777u,
                           (unsigned long)meta.size, meta.removed);
        return shm_publish(name, shmid, text, (size_t)len, 0) == 0 ? 0 : -1;
    }
    case IPC_RMID: {
        if (meta.removed) return 0;
        // The key no longer finds it at once; the segment itself stays attachable for a while (see
        // SHM_RMID_GRACE), then the next shmget() that creates one deletes its files
        if (meta.key != IPC_PRIVATE) {
            char key_name[32], text[32];
            snprintf(key_name, sizeof(key_name), "key-%lx", meta.key);
            if (shm_read_small(key_name, text, sizeof(text)) > 0 && atoi(text) == shmid) shm_unlink_file(key_name);
        }
        if (shm_rmid_grace() <= 0) {
            shm_remove(shmid, IPC_PRIVATE);
            return 0;
        }
        char name[32], text[128];
        snprintf(name, sizeof(name), "id-%d", shmid);
        int len = snprintf(text, sizeof(text), "%d %lx %o %lu %ld\n", meta.pid, meta.key, meta.mode, (unsigned long)meta.size,
                           shm_clock());
        if (shm_publish(name, shmid, text, (size_t)len, 0) != 0) shm_remove(shmid, IPC_PRIVATE);
        shm_collect();
        return 0;
    }
    default:
        errno = EINVAL;
        return -1;
    }
}

#endif /* !CORTEX_HOST_TEST */
