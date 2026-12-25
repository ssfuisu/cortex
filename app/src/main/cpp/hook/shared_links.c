// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Hard links whose contents are shared (#129). link() makes a copy (hardlinks.c), which is all that most
// programs need: they link a file to give it a second name before they replace or remove the first
// (dpkg, git, lock files). A program that writes to one of the names, though, expects to find it under the
// others too: "ln h1 h2; echo x >> h1; cat h2".
//
// So the copies stay copies, plain files that every program can read (static ones and Android's too), until
// one of them is about to be changed in place: opened for writing, cut off, or given another mode,
// owner or time. From then on that file, the group's holder, is the file of all of its names. The hook
// opens and looks at the holder wherever one of the other names is asked for: its descriptors, locks,
// mappings and watches are those of one file, as with a real link. The other copies stay where they are,
// for their names, and their contents do not matter any more.
//
// Where the holder is (its path) is in a record in $CORTEX_ROOT/var/lib/cortex/hardlinks.paths, changed under
// the lock of the links' table and read with its sequence number (hardlinks.c). When the holder's name is
// removed or replaced and others are left, the holder is moved: to a name that is known, else to
// var/lib/cortex/links, from where the first of the names that is opened takes it (hl_bring).
//
// Not covered: a descriptor of another copy that was opened before the first change keeps the contents it
// was opened with; and programs that make their own system calls outside the hook (static ones) see
// each name's own copy.

// ---- The records --------------------------------------------------------------------------

#define CORTEX_HLP_MAGIC 0x70726c43u
#define CORTEX_HLP_VERSION 1u
#define CORTEX_HLP_RECORDS 2048u
#define CORTEX_HLP_PATH 4084u

typedef struct {
    uint64_t dev, ino;           // the holder
    uint64_t other_ino;          // the copy that `other` names, 0: none
    char path[CORTEX_HLP_PATH];  // the holder's path, as the kernel has it
    char other[CORTEX_HLP_PATH]; // another name of the group, when it is known
} cortex_hlp_record_t;

typedef struct {
    uint32_t magic, version;
    uint32_t pad[14];
    uint8_t used[CORTEX_HLP_RECORDS];
    uint8_t to_page[0x10000 - 64 - CORTEX_HLP_RECORDS];
    cortex_hlp_record_t records[CORTEX_HLP_RECORDS]; // (the file has holes: only what is used takes room)
} cortex_hlp_table_t;

#define CORTEX_HLP_MAP_SIZE sizeof(cortex_hlp_table_t)

static cortex_hlp_table_t *g_hlp_table = NULL;
static uint64_t g_hlp_dev = 0; // the file system of the rootfs: only its files can be moved to the store

static size_t hlp_path(char *buf, size_t size, const char *rel) {
    size_t n = cortex_append(buf, size, 0, g_cortex_root, g_cortex_root_len);
    size_t len = strlen(rel);
    n = cortex_append(buf, size, n, rel, len);
    return g_cortex_root_len > 0 && n == g_cortex_root_len + len ? n : 0;
}

// The records' table; NULL when there is none (yet: only a writer, who holds the lock, makes it)
static cortex_hlp_table_t *hlp_table(int create) {
    cortex_hlp_table_t *p = __atomic_load_n(&g_hlp_table, __ATOMIC_ACQUIRE);
    if (p || !g_hl_shared) return p;
    int saved_errno = errno;
    char path[PATH_MAX];
    struct stat st;
    int fd = hlp_path(path, sizeof(path), "/var/lib/cortex/hardlinks.paths") ? hl_open_file(path, create) : -1;
    if (fd >= 0 && real_fstatat(AT_FDCWD, path, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        off_t size = hl_file_size(fd);
        if (size >= 0 && (size_t)size < CORTEX_HLP_MAP_SIZE && create && ftruncate(fd, (off_t)CORTEX_HLP_MAP_SIZE) == 0) size = (off_t)CORTEX_HLP_MAP_SIZE;
        void *m = size >= (off_t)CORTEX_HLP_MAP_SIZE ? mmap(NULL, CORTEX_HLP_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        if (m != MAP_FAILED) {
            p = (cortex_hlp_table_t *)m;
            if (p->magic != CORTEX_HLP_MAGIC || p->version != CORTEX_HLP_VERSION) {
                if (create) {
                    memset(p->used, 0, sizeof(p->used));
                    p->version = CORTEX_HLP_VERSION;
                    __atomic_store_n(&p->magic, CORTEX_HLP_MAGIC, __ATOMIC_RELEASE);
                } else {
                    munmap(m, CORTEX_HLP_MAP_SIZE);
                    p = NULL;
                }
            }
        }
        if (p) {
            cortex_hlp_table_t *none = NULL;
            __atomic_store_n(&g_hlp_dev, (uint64_t)st.st_dev, __ATOMIC_RELAXED);
            if (!__atomic_compare_exchange_n(&g_hlp_table, &none, p, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                munmap(p, CORTEX_HLP_MAP_SIZE); // another thread was first
                p = none;
            }
        }
    }
    if (fd >= 0) syscall(SYS_close, fd);
    errno = saved_errno;
    return p;
}

static cortex_hlp_record_t *hlp_record(uint32_t rec) {
    cortex_hlp_table_t *p = hlp_table(0);
    return p && rec >= 1 && rec <= CORTEX_HLP_RECORDS ? &p->records[rec - 1] : NULL;
}

static void hl_count_shared(cortex_hl_table_t *t, int add) {
    uint32_t n = __atomic_load_n(&t->shared, __ATOMIC_RELAXED);
    __atomic_store_n(&t->shared, add > 0 ? n + 1 : n > 0 ? n - 1 : 0, __ATOMIC_RELAXED);
}

static uint32_t hl_new_record_locked(cortex_hl_table_t *t) {
    cortex_hlp_table_t *p = hlp_table(1);
    if (!p) return 0;
    if (t->shared == 0) memset(p->used, 0, sizeof(p->used)); // (left by a table that is gone)
    for (uint32_t i = 0; i < CORTEX_HLP_RECORDS; i++) {
        if (p->used[i]) continue;
        p->used[i] = 1;
        p->records[i].other_ino = 0;
        p->records[i].other[0] = '\0';
        hl_count_shared(t, 1);
        return i + 1;
    }
    return 0; // as many as there can be: the group stays one of copies
}

static void hl_free_record_locked(cortex_hl_table_t *t, uint32_t rec, int remove_file) {
    cortex_hlp_record_t *r = hlp_record(rec);
    if (!r || !g_hlp_table->used[rec - 1]) return;
    if (remove_file) cortex_libc_syscall(SYS_unlinkat, AT_FDCWD, r->path, 0);
    g_hlp_table->used[rec - 1] = 0;
    hl_count_shared(t, -1);
}

// Whether there are links at all: what the calls that change a file ask first. The first link of a rootfs makes the
// table, and a process that has just looked for it in vain (a shell, whose "ln" made the link) looks
// again now, not a second later: the change of one of the names is what must not be missed.
static inline int hl_any_to_change(void) {
    if (__atomic_load_n(&g_hl_table, __ATOMIC_ACQUIRE) == NULL) __atomic_store_n(&g_hl_next_try, 0, __ATOMIC_RELAXED);
    return hardlinks_maybe_any();
}

// Before a process starts another: the table is made now, and both have it. (A program that looks for it a second
// later only would not see what its child has linked and written meanwhile.)
__attribute__((unused)) static void hl_ready_for_children(void) {
    static int asked = 0;
    if (__atomic_load_n(&g_hl_table, __ATOMIC_ACQUIRE) || g_cortex_root_len == 0 || __atomic_exchange_n(&asked, 1, __ATOMIC_RELAXED)) return;
    // (a signal handler that forks may have interrupted the one that holds the lock)
    if (pthread_mutex_trylock(&g_hardlinks_lock) != 0) return;
    pthread_mutex_unlock(&g_hardlinks_lock);
    hl_table(1);
}

// Whether any group has a file of its own: what the reading calls ask first
static inline int hl_shared_any(void) {
    cortex_hl_table_t *t = hl_table(0);
    return t && __atomic_load_n(&t->shared, __ATOMIC_RELAXED) > 0;
}

// ---- Which file a name stands for ---------------------------------------------------------

enum { HL_NONE = 0, HL_COPY, HL_HOLDER, HL_STALE };

struct hl_where {
    cortex_hl_slot_t slot;
    int broken;             // the group's own file is not where the record says: it has none any more
    struct stat st;         // of the group's own file (HL_STALE)
    char path[CORTEX_HLP_PATH];
};

// What the file st is of: no emulated link (HL_NONE), a copy like the others (HL_COPY), its group's own
// file (HL_HOLDER), or a copy that is not looked at any more, whose file is w->path (HL_STALE)
static __attribute__((noinline)) int hl_lookup(const struct stat *st, struct hl_where *w) {
    cortex_hl_table_t *t = hl_table(0);
    w->broken = 0;
    if (!t || !S_ISREG(st->st_mode)) return HL_NONE;
    for (int tries = 0; tries < 256; tries++) {
        uint32_t seq = 0;
        if (!hl_read_at(t, st->st_dev, st->st_ino, &w->slot, &seq)) return HL_NONE;
        const int holder = (w->slot.flags & CORTEX_HL_HOLDER) != 0;
        if (!holder && w->slot.mtime_sec != (int64_t)st->st_mtim.tv_sec) return HL_NONE; // changed by itself since
        if (w->slot.rec == 0) return HL_COPY;
        cortex_hlp_record_t *r = hlp_record(w->slot.rec);
        if (!r) return holder ? HL_NONE : HL_COPY;
        uint64_t dev = r->dev, ino = r->ino;
        size_t len = strnlen(r->path, sizeof(w->path) - 1);
        memcpy(w->path, r->path, len);
        w->path[len] = '\0';
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&t->seq, __ATOMIC_RELAXED) != seq) continue;
        if (real_fstatat(AT_FDCWD, w->path, &w->st, AT_SYMLINK_NOFOLLOW) == 0) {
            if ((uint64_t)w->st.st_dev == dev && (uint64_t)w->st.st_ino == ino) {
                if (!holder) return HL_STALE;
                if ((uint64_t)st->st_dev == dev && (uint64_t)st->st_ino == ino) return HL_HOLDER;
            }
        } else if (errno == EACCES) {
            return holder ? HL_HOLDER : HL_COPY; // it cannot be told: its directory is closed
        }
        // Not there: it was moved just now, or by a program that does not know of the links
        if (__atomic_load_n(&t->seq, __ATOMIC_ACQUIRE) == seq) {
            w->broken = 1;
            return holder ? HL_NONE : HL_COPY;
        }
    }
    return HL_NONE;
}

static int hl_shared_member(const struct stat *st) {
    struct hl_where w;
    int saved_errno = errno;
    int kind = hl_lookup(st, &w);
    errno = saved_errno;
    return kind == HL_HOLDER || kind == HL_STALE;
}

// The path of an open file as the kernel has it (O_PATH descriptors too), when it is st's; or 0
static int hl_path_of_fd(int fd, const struct stat *st, char *buf, size_t size) {
    char link[64];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    long n = cortex_libc_syscall(SYS_readlinkat, AT_FDCWD, link, buf, size - 1);
    if (n <= 0 || (size_t)n >= size - 1 || buf[0] != '/') return 0;
    buf[n] = '\0';
    struct stat now;
    return !st || (real_fstatat(AT_FDCWD, buf, &now, AT_SYMLINK_NOFOLLOW) == 0 && now.st_ino == st->st_ino && now.st_dev == st->st_dev);
}

static int hl_open_path(int dirfd, const char *path, int flags) {
    return (int)cortex_libc_syscall(SYS_openat, dirfd, path, O_PATH | O_CLOEXEC | flags, 0);
}

// ---- The first change ---------------------------------------------------------------------

// Makes the copy fd, st, which is about to be changed, the file of all of its names. HL_HOLDER when it is, or
// what it turned out to be (HL_STALE: another one was made so meanwhile); HL_COPY when it cannot be done.
static __attribute__((noinline)) int hl_share_fd(int fd, const struct stat *st, struct hl_where *w) {
    cortex_hl_table_t *t = hl_table(0);
    char path[CORTEX_HLP_PATH];
    if (!t || !g_hl_shared || st->st_nlink == 0 || !hl_path_of_fd(fd, st, path, sizeof(path))) return HL_COPY;
    int lock = hl_write_begin(t);
    int kind = HL_COPY;
    uint32_t rec = 0;
    long i = hl_find_locked(t, st->st_dev, st->st_ino);
    if (i >= 0 && t->slots[i].rec && w->broken) {
        // The group lost its file: the copies are what is left, and this one is the next
        long holder = -1;
        for (uint32_t k = 0; k < CORTEX_HL_SLOTS; k++) {
            if (t->slots[k].state == CORTEX_HL_USED && t->slots[k].rec == t->slots[i].rec && (t->slots[k].flags & CORTEX_HL_HOLDER)) holder = (long)k;
        }
        if (holder >= 0) hl_remove_copy_locked(t, holder);
        i = hl_find_locked(t, st->st_dev, st->st_ino);
    }
    if (i < 0) {
        kind = HL_NONE;
    } else if (t->slots[i].rec) {
        kind = HL_STALE; // looked up again below
    } else {
        rec = hlp_table(1) && (uint64_t)st->st_dev == g_hlp_dev ? hl_new_record_locked(t) : 0;
        if (rec) {
            cortex_hlp_record_t *r = hlp_record(rec);
            r->dev = st->st_dev;
            r->ino = st->st_ino;
            memcpy(r->path, path, strlen(path) + 1);
            for (uint32_t k = 0; k < CORTEX_HL_SLOTS; k++) {
                if (hl_in_group(&t->slots[k], t->slots[i].group_dev, t->slots[i].group_ino)) t->slots[k].rec = rec;
            }
            t->slots[i].flags = CORTEX_HL_HOLDER;
            kind = HL_HOLDER;
        }
    }
    hl_write_end(t, lock);
    if (kind == HL_STALE) return hl_lookup(st, w);
    // A rename of the file between the two moments knew nothing of the record
    struct stat now;
    if (kind == HL_HOLDER && (real_fstatat(AT_FDCWD, path, &now, AT_SYMLINK_NOFOLLOW) != 0 || now.st_ino != st->st_ino) &&
        hl_path_of_fd(fd, st, path, sizeof(path))) {
        lock = hl_write_begin(t);
        cortex_hlp_record_t *r = hlp_record(rec);
        if (g_hlp_table->used[rec - 1] && r->ino == (uint64_t)st->st_ino) memcpy(r->path, path, strlen(path) + 1);
        hl_write_end(t, lock);
    }
    return kind;
}

// (buf, in this function and those below, may be where path is)
// The path to use for a call that changes the file at path (writes to it, cuts it off, or changes what stat()
// says of it): path itself, or the one of the group's own file, in buf
static __attribute__((noinline)) const char *hl_before_change_slow(int dirfd, const char *path, int nofollow, char *buf) {
    int saved_errno = errno;
    const char *use = path;
    struct stat st;
    if (path && real_fstatat(dirfd, path, &st, nofollow ? AT_SYMLINK_NOFOLLOW : 0) == 0 && S_ISREG(st.st_mode)) {
        struct hl_where w;
        int kind = hl_lookup(&st, &w);
        if (kind == HL_COPY) {
            int fd = hl_open_path(dirfd, path, nofollow ? O_NOFOLLOW : 0);
            if (fd >= 0) {
                kind = hl_share_fd(fd, &st, &w);
                cortex_libc_syscall(SYS_close, fd);
            }
        }
        if (kind == HL_STALE) use = (const char *)memcpy(buf, w.path, strlen(w.path) + 1);
    }
    errno = saved_errno;
    return use;
}

static inline const char *hl_before_change(int dirfd, const char *path, int nofollow, char *buf) {
    return hl_any_to_change() ? hl_before_change_slow(dirfd, path, nofollow, buf) : path;
}

// The same for a call that only looks at the file
static __attribute__((noinline)) const char *hl_to_read_slow(int dirfd, const char *path, int nofollow, char *buf) {
    int saved_errno = errno;
    struct stat st;
    struct hl_where w;
    const char *use = path;
    if (path && real_fstatat(dirfd, path, &st, nofollow ? AT_SYMLINK_NOFOLLOW : 0) == 0 && hl_lookup(&st, &w) == HL_STALE)
        use = (const char *)memcpy(buf, w.path, strlen(w.path) + 1);
    errno = saved_errno;
    return use;
}

static inline const char *hl_to_read(int dirfd, const char *path, int nofollow, char *buf) {
    return hl_shared_any() ? hl_to_read_slow(dirfd, path, nofollow, buf) : path;
}

// For fchmod(), fchown() and futimens(): whether the file of the descriptor is the group's own by now (0), or
// the change belongs to the file whose path is put in buf (1)
static __attribute__((noinline)) int hl_fd_before_change_slow(int fd, char *buf) {
    int saved_errno = errno;
    struct stat st;
    struct hl_where w;
    int kind = HL_NONE;
    if (real_fstatat(fd, "", &st, AT_EMPTY_PATH) == 0 && S_ISREG(st.st_mode)) {
        kind = hl_lookup(&st, &w);
        if (kind == HL_COPY) kind = hl_share_fd(fd, &st, &w);
        if (kind == HL_STALE) memcpy(buf, w.path, strlen(w.path) + 1);
    }
    errno = saved_errno;
    return kind == HL_STALE;
}

static inline int hl_fd_before_change(int fd, char *buf) {
    return hl_any_to_change() ? hl_fd_before_change_slow(fd, buf) : 0;
}

// chmod() and utimensat() that change nothing (dpkg and tar give a link the mode and time it has) leave the
// copies as they are. times: utimensat()'s, NULL for chmod(), whose mode is `mode`; now: times that
// say "now".
static int hl_changes_nothing(const struct stat *st, mode_t mode, const struct timespec *times, int now) {
    if (now) return 0;
    if (!times) return (st->st_mode & 07777) == (mode & 07777);
    if (times[1].tv_nsec == UTIME_OMIT) return 1; // (the time of the last access: each copy's own)
    if (times[1].tv_nsec == UTIME_NOW) return 0;
    return times[1].tv_sec == st->st_mtim.tv_sec && times[1].tv_nsec == st->st_mtim.tv_nsec;
}

static const char *hl_before_attr(int dirfd, const char *path, int nofollow, mode_t mode, const struct timespec *times, int now, char *buf) {
    if (!path || !hl_any_to_change()) return path;
    struct stat st;
    path = hl_to_read(dirfd, path, nofollow, buf);
    int saved_errno = errno;
    int same = real_fstatat(dirfd, path, &st, nofollow ? AT_SYMLINK_NOFOLLOW : 0) != 0 || hl_changes_nothing(&st, mode, times, now);
    errno = saved_errno;
    return same ? path : hl_before_change_slow(dirfd, path, nofollow, buf);
}

static __attribute__((unused)) int hl_fd_before_attr(int fd, mode_t mode, const struct timespec *times, int now, char *buf) {
    if (!hl_any_to_change()) return 0;
    struct stat st;
    int saved_errno = errno;
    int same = real_fstatat(fd, "", &st, AT_EMPTY_PATH) != 0 || hl_changes_nothing(&st, mode, times, now);
    errno = saved_errno;
    return same && !hl_shared_any() ? 0 : hl_fd_before_change_slow(fd, buf);
}

static const char *hl_chown_path(int dirfd, const char *path, int flags, char *buf) {
    return hl_to_read(dirfd, path, flags & AT_SYMLINK_NOFOLLOW, buf);
}

static void hl_before_chown(int dirfd, const char *path, int flags, struct stat *real) {
    if (!hl_any_to_change()) return;
    char own[PATH_MAX];
    own[0] = '\0';
    if (path) hl_before_change_slow(dirfd, path, flags & AT_SYMLINK_NOFOLLOW, own);
    else hl_fd_before_change_slow(dirfd, own);
    if (own[0] == '/') real_fstatat(AT_FDCWD, own, real, AT_SYMLINK_NOFOLLOW);
}

// ---- Moving the group's own file ----------------------------------------------------------

// The path of a name as the kernel has it, the name itself not followed when it is a link
static int hl_name_path(int dirfd, const char *path, char *buf, size_t size) {
    char dir[PATH_MAX];
    size_t len = path ? strlen(path) : 0;
    while (len > 1 && path[len - 1] == '/') len--;
    if (len == 0 || len >= sizeof(dir)) return 0;
    memcpy(dir, path, len);
    dir[len] = '\0';
    char *slash = strrchr(dir, '/');
    const char *name = slash ? slash + 1 : dir;
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    char base[NAME_MAX + 1];
    size_t nlen = strlen(name);
    if (nlen > NAME_MAX) return 0;
    memcpy(base, name, nlen + 1);
    if (slash == dir) dir[1] = '\0';
    else if (slash) *slash = '\0';
    else strcpy(dir, ".");
    int fd = hl_open_path(dirfd, dir, O_DIRECTORY);
    if (fd < 0) return 0;
    int ok = hl_path_of_fd(fd, NULL, buf, size);
    cortex_libc_syscall(SYS_close, fd);
    size_t n = ok ? strlen(buf) : 0;
    if (!ok || n + 1 + nlen >= size) return 0;
    if (n > 1) buf[n++] = '/';
    memcpy(buf + n, base, nlen + 1);
    return 1;
}

static long hl_renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
#ifdef SYS_renameat
    if (flags == 0) return cortex_libc_syscall(SYS_renameat, olddirfd, oldpath, newdirfd, newpath);
#endif
#ifdef SYS_renameat2
    return cortex_libc_syscall(SYS_renameat2, olddirfd, oldpath, newdirfd, newpath, (long)flags);
#else
    errno = ENOSYS;
    return -1;
#endif
}

// The holder in slot i, whose name dirfd/path is about to go, gets another name of its group, or a place in the
// store. 0, or -1 with errno: nothing was changed.
static int hl_move_holder_locked(cortex_hl_table_t *t, long i, int dirfd, const char *path) {
    cortex_hl_slot_t *s = &t->slots[i];
    cortex_hlp_record_t *r = hlp_record(s->rec);
    if (!r) {
        errno = ENOENT;
        return -1;
    }
    struct stat st;
    long other = -1;
    if (r->other_ino && real_fstatat(AT_FDCWD, r->other, &st, AT_SYMLINK_NOFOLLOW) == 0 && (uint64_t)st.st_ino == r->other_ino) {
        other = hl_find_locked(t, st.st_dev, st.st_ino);
        if (other >= 0 && (t->slots[other].rec != s->rec || other == i)) other = -1;
    }
    if (other >= 0 && hl_renameat2(dirfd, path, AT_FDCWD, r->other, 0) == 0) {
        memcpy(r->path, r->other, strlen(r->other) + 1);
        r->other_ino = 0;
        hl_remove_copy_locked(t, other); // the copy that had the name
        return 0;
    }
    char store[PATH_MAX];
    size_t n = hlp_path(store, sizeof(store), "/var/lib/cortex/links");
    if (n == 0) {
        errno = ENOENT;
        return -1;
    }
    cortex_libc_syscall(SYS_mkdirat, AT_FDCWD, store, 0700);
    int len = snprintf(store + n, sizeof(store) - n, "/%u-%llu", (unsigned)s->rec, (unsigned long long)s->ino);
    if (len <= 0 || n + (size_t)len >= sizeof(r->path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (hl_renameat2(dirfd, path, AT_FDCWD, store, 0) != 0) return -1;
    memcpy(r->path, store, n + (size_t)len + 1);
    s->flags |= CORTEX_HL_STORED;
    hl_update_group_locked(t, s->group_dev, s->group_ino);
    return 0;
}

// For the removal of a name (unlink): 1 when it was done here, the result in *ret, because the name's file goes
// on to be that of others; 0 when it is a name like any other
static __attribute__((noinline)) int hl_unlink_slow(int dirfd, const char *path, int *ret) {
    int saved_errno = errno;
    struct stat st;
    struct hl_where w;
    int done = 0;
    if (path && real_fstatat(dirfd, path, &st, AT_SYMLINK_NOFOLLOW) == 0 && hl_lookup(&st, &w) == HL_HOLDER) {
        cortex_hl_table_t *t = hl_table(0);
        int lock = hl_write_begin(t);
        long i = hl_find_locked(t, st.st_dev, st.st_ino);
        if (i >= 0 && (t->slots[i].flags & (CORTEX_HL_HOLDER | CORTEX_HL_STORED)) == CORTEX_HL_HOLDER) {
            *ret = hl_move_holder_locked(t, i, dirfd, path);
            // (another file system, a full disk: the file is removed, the others keep what they have)
            done = *ret == 0 || errno == EACCES || errno == EPERM || errno == EROFS;
        }
        int err = errno;
        hl_write_end(t, lock);
        errno = err;
    }
    if (!done || *ret == 0) errno = saved_errno;
    return done;
}

static inline int hl_unlink(int dirfd, const char *path, int *ret) {
    return hl_shared_any() ? hl_unlink_slow(dirfd, path, ret) : 0;
}

// p, which is `from` or something in it, with `to` in its place
static void hl_moved_path(char *p, const char *from, const char *to) {
    size_t n = strlen(from), m = strlen(to), rest = strlen(p + n);
    if (m + rest >= CORTEX_HLP_PATH) return;
    memmove(p + m, p + n, rest + 1);
    memcpy(p, to, m);
}

static int hl_path_in(const char *p, const char *dir) {
    size_t n = strlen(dir);
    return strncmp(p, dir, n) == 0 && (p[n] == '\0' || p[n] == '/');
}

// The records after `from` was renamed to `to` (or the two were exchanged)
static void hl_names_moved_locked(const char *from, const char *to, int exchanged) {
    cortex_hlp_table_t *p = hlp_table(0);
    for (uint32_t i = 0; p && i < CORTEX_HLP_RECORDS; i++) {
        if (!p->used[i]) continue;
        char *names[2] = { p->records[i].path, p->records[i].other_ino ? p->records[i].other : NULL };
        for (int k = 0; k < 2; k++) {
            if (!names[k]) continue;
            if (hl_path_in(names[k], from)) hl_moved_path(names[k], from, to);
            else if (exchanged && hl_path_in(names[k], to)) hl_moved_path(names[k], to, from);
        }
    }
}

// A rename that moves a group's own file, or a directory that may have one in it, or (sn) takes the name of one
static __attribute__((noinline)) int hl_rename_moving(int od, const char *op, int nd, const char *np, unsigned int flags,
                                                      const struct stat *sn, int displaces, int *ret, int *replaced) {
    char from[CORTEX_HLP_PATH], to[CORTEX_HLP_PATH];
    if (!hl_name_path(od, op, from, sizeof(from)) || !hl_name_path(nd, np, to, sizeof(to))) return 0;
    const int exchange = (flags & RENAME_EXCHANGE) != 0;
    int saved_errno = errno;
    cortex_hl_table_t *t = hl_table(0);
    int lock = hl_write_begin(t);
    long i = displaces ? hl_find_locked(t, sn->st_dev, sn->st_ino) : -1;
    *replaced = 1;
    if (i >= 0 && (t->slots[i].flags & (CORTEX_HL_HOLDER | CORTEX_HL_STORED)) == CORTEX_HL_HOLDER) {
        // The file of others is about to be replaced: the two change places, and it is moved from there. No
        // moment without a file of that name, as with any rename.
        *replaced = 0;
        *ret = (int)hl_renameat2(od, op, nd, np, RENAME_EXCHANGE);
        if (*ret == 0) {
            hl_names_moved_locked(from, to, 1);
            if (hl_move_holder_locked(t, i, od, op) != 0) {
                int err = errno;
                if (hl_renameat2(od, op, nd, np, RENAME_EXCHANGE) == 0) hl_names_moved_locked(from, to, 1);
                errno = err;
                *ret = -1;
            }
        } else if (errno == EINVAL || errno == ENOSYS) {
            // Not here (FUSE, a kernel without it): one after the other
            *ret = hl_move_holder_locked(t, i, nd, np);
            if (*ret == 0) {
                *ret = (int)hl_renameat2(od, op, nd, np, 0);
                if (*ret == 0) hl_names_moved_locked(from, to, 0);
            }
        }
    } else {
        *ret = (int)hl_renameat2(od, op, nd, np, flags);
        if (*ret == 0) {
            long n = sn && !exchange && !S_ISDIR(sn->st_mode) ? hl_find_locked(t, sn->st_dev, sn->st_ino) : -1;
            if (n >= 0) hl_remove_copy_locked(t, n); // its name was taken
            hl_names_moved_locked(from, to, exchange);
        }
    }
    int err = errno;
    hl_write_end(t, lock);
    errno = *ret == 0 ? saved_errno : err;
    return 1;
}

// What a rename needs to know of a name
struct hl_name {
    struct stat st;
    int kind;
    uint64_t group_dev, group_ino;
};

static __attribute__((noinline)) int hl_look_at(int dirfd, const char *path, struct hl_name *n) {
    struct hl_where w;
    n->kind = HL_NONE;
    if (real_fstatat(dirfd, path, &n->st, AT_SYMLINK_NOFOLLOW) != 0) return 0;
    n->kind = hl_lookup(&n->st, &w);
    n->group_dev = w.slot.group_dev;
    n->group_ino = w.slot.group_ino;
    return 1;
}

// For a rename: 1 when it was done here, the result in *ret. *replaced says whether the file that had the new
// name is gone (0: it goes on to be that of others, so what is recorded of it stays).
static __attribute__((noinline)) int hl_rename_slow(int od, const char *op, int nd, const char *np, unsigned int flags,
                                                    int *ret, int *replaced) {
    int saved_errno = errno, done = 0;
    struct hl_name o, n;
    if (!op || !np) return 0;
    const int have_n = hl_look_at(nd, np, &n), any_shared = hl_shared_any();
    if ((n.kind != HL_NONE || any_shared) && hl_look_at(od, op, &o)) {
        if (flags == 0 && o.kind && n.kind && (o.st.st_ino != n.st.st_ino || o.st.st_dev != n.st.st_dev) &&
            o.group_ino == n.group_ino && o.group_dev == n.group_dev) {
            // Two names of one file: rename() leaves both, as POSIX has it (mv then removes the old one)
            *ret = 0;
            *replaced = 0;
            done = 1;
        } else if (any_shared) {
            const int exchange = (flags & RENAME_EXCHANGE) != 0;
            const int moves = S_ISDIR(o.st.st_mode) || o.kind == HL_HOLDER ||
                              (exchange && have_n && (S_ISDIR(n.st.st_mode) || n.kind == HL_HOLDER));
            const int displaces = flags == 0 && n.kind == HL_HOLDER && !S_ISDIR(o.st.st_mode);
            if (moves || displaces) {
                errno = saved_errno;
                return hl_rename_moving(od, op, nd, np, flags, have_n ? &n.st : NULL, displaces, ret, replaced);
            }
        }
    }
    errno = saved_errno;
    return done;
}

static inline int hl_rename(int od, const char *op, int nd, const char *np, unsigned int flags, int *ret, int *replaced) {
    return hardlinks_maybe_any() ? hl_rename_slow(od, op, nd, np, flags, ret, replaced) : 0;
}

// Puts the group's own file in the place of the copy at path (st), whose name is asked for: the copy goes where the
// file was, or away when the file has been in the store. For programs that are about to be started, which
// the kernel and ld.so open by themselves, and to empty the store. 1 when the name has the file now.
static __attribute__((noinline)) int hl_bring_slow(int dirfd, const char *path, int only_stored) {
    int saved_errno = errno, brought = 0;
    struct stat st;
    struct hl_where w;
    char name[CORTEX_HLP_PATH];
    if (path && real_fstatat(dirfd, path, &st, 0) == 0 && hl_lookup(&st, &w) == HL_STALE) {
        int fd = hl_open_path(dirfd, path, 0);
        int known = fd >= 0 && hl_path_of_fd(fd, &st, name, sizeof(name));
        if (fd >= 0) cortex_libc_syscall(SYS_close, fd);
        cortex_hl_table_t *t = hl_table(0);
        int lock = known ? hl_write_begin(t) : -1;
        long i = known ? hl_find_locked(t, st.st_dev, st.st_ino) : -1;
        long h = i >= 0 && t->slots[i].rec == w.slot.rec ? hl_find_locked(t, w.st.st_dev, w.st.st_ino) : -1;
        cortex_hlp_record_t *r = h >= 0 && t->slots[h].rec == t->slots[i].rec ? hlp_record(t->slots[h].rec) : NULL;
        if (r && (t->slots[h].flags & CORTEX_HL_STORED)) {
            if (hl_renameat2(AT_FDCWD, r->path, AT_FDCWD, name, 0) == 0) {
                memcpy(r->path, name, strlen(name) + 1);
                t->slots[h].flags &= ~CORTEX_HL_STORED;
                if (r->other_ino == (uint64_t)st.st_ino) r->other_ino = 0;
                hl_remove_copy_locked(t, i);
                brought = 1;
            }
        } else if (r && !only_stored && hl_renameat2(AT_FDCWD, r->path, AT_FDCWD, name, RENAME_EXCHANGE) == 0) {
            memcpy(r->other, r->path, sizeof(r->other));
            r->other_ino = (uint64_t)st.st_ino;
            memcpy(r->path, name, strlen(name) + 1);
            brought = 1;
        }
        if (known) hl_write_end(t, lock);
    }
    errno = saved_errno;
    return brought;
}

// Whether a group's own file is in the store
static int hl_is_stored(const char *path) {
    return strstr(path, "/var/lib/cortex/links/") != NULL;
}

// The path to start the program at path from
static const char *hl_to_exec(const char *path, char *buf) {
    if (!hl_shared_any() || hl_bring_slow(AT_FDCWD, path, 0)) return path;
    return hl_to_read_slow(AT_FDCWD, path, 0, buf);
}

// ---- open() and stat() --------------------------------------------------------------------

#ifndef CORTEX_HOST_TEST
static int open_as_root_after_refusal(int dirfd, const char *target, int flags, mode_t mode, int has_mode);
#endif

// A descriptor that was opened at a name without a look at what the name is (that is asked now, of the
// descriptor, which costs less): the same number, of the group's own file. flags are open()'s.
static __attribute__((noinline)) int hl_opened_slow(int fd, int flags) {
    int saved_errno = errno;
    struct stat st;
    struct hl_where w;
    const int writes = (flags & O_PATH) == 0 && (flags & O_ACCMODE) != O_RDONLY;
    if ((writes || hl_shared_any()) && real_fstatat(fd, "", &st, AT_EMPTY_PATH) == 0 && S_ISREG(st.st_mode)) {
        int kind = hl_lookup(&st, &w);
        if (kind == HL_COPY && writes) kind = hl_share_fd(fd, &st, &w);
        if (kind == HL_STALE) {
            // The store is emptied by the first name that is opened, whose copy is gone then
            char name[CORTEX_HLP_PATH];
            const int here = hl_is_stored(w.path) && hl_path_of_fd(fd, &st, name, sizeof(name)) && hl_bring_slow(AT_FDCWD, name, 1);
            const char *path = here ? name : w.path;
            int again = -1;
            for (int tries = 0; tries < 8 && again < 0; tries++) {
                again = (int)cortex_libc_syscall(SYS_openat, AT_FDCWD, path, (flags & ~(O_CREAT | O_EXCL | O_TRUNC | O_NOFOLLOW)) | O_CLOEXEC, 0);
                struct stat now;
                if (again >= 0 && (real_fstatat(again, "", &now, AT_EMPTY_PATH) != 0 || now.st_ino != w.st.st_ino || now.st_dev != w.st.st_dev)) {
                    cortex_libc_syscall(SYS_close, again);
                    again = -1;
                }
#ifndef CORTEX_HOST_TEST
                if (again < 0 && errno == EACCES) again = open_as_root_after_refusal(AT_FDCWD, path, (flags & ~(O_CREAT | O_EXCL | O_TRUNC)) | O_CLOEXEC, 0, 0);
#endif
                if (again < 0 && errno == EACCES) {
                    cortex_libc_syscall(SYS_close, fd);
                    errno = EACCES; // (this copy had a mode that let it be opened, the file has not)
                    return -1;
                }
                if (again < 0 && (here || hl_lookup(&st, &w) != HL_STALE)) break;
            }
            if (again >= 0) {
                cortex_libc_syscall(SYS_dup3, again, fd, (long)(flags & O_CLOEXEC));
                cortex_libc_syscall(SYS_close, again);
            }
        }
    }
    errno = saved_errno;
    return fd;
}

static inline int hl_opened(int fd, int flags) {
    if (fd < 0) return fd;
    const int writes = (flags & O_PATH) == 0 && (flags & O_ACCMODE) != O_RDONLY;
    return (writes ? hl_any_to_change() : hl_shared_any()) ? hl_opened_slow(fd, flags) : fd;
}

// What stat() found at a name, when that is a copy: what it says of the group's own file
static __attribute__((noinline)) void hl_stat_shared_slow(struct stat *st) {
    struct hl_where w;
    int saved_errno = errno;
    if (hl_lookup(st, &w) == HL_STALE) *st = w.st;
    errno = saved_errno;
}

// ---- System calls that a program makes itself ---------------------------------------------
// syscall(), and the calls of Bun and of Rust's rustix (bun_syscalls.c), whose paths are mapped already: a[] are
// the arguments. Before the call: 1 when it was done here, with the kernel's answer in *r, else 0, with
// the path of the group's own file in the argument when it is another (in buf). After it: the answer to give.

#ifndef __NR_openat2
#define __NR_openat2 437
#endif
#ifndef __NR_fchmodat2
#define __NR_fchmodat2 452
#endif

static __attribute__((unused)) int hl_raw_before(long nr, long *a, char *buf, long *r) {
    if (!hardlinks_maybe_any()) return 0;
    const int saved_errno = errno;
    int ret = 0, done = 0, replaced = 0;
    static const struct timespec now[2];
    if (nr == SYS_openat || nr == __NR_openat2) {
        if (nr == __NR_openat2 && !a[2]) return 0;
        // struct open_how: flags, mode, resolve
        const uint64_t *how = nr == __NR_openat2 ? (const uint64_t *)a[2] : NULL;
        const int flags = how ? (int)how[0] : (int)a[2];
        if ((flags & O_TRUNC) && !(how && how[2])) a[1] = (long)hl_before_change((int)a[0], (const char *)a[1], flags & O_NOFOLLOW, buf);
    } else if (nr == SYS_unlinkat) {
        done = !(a[2] & AT_REMOVEDIR) && hl_unlink((int)a[0], (const char *)a[1], &ret);
#ifdef SYS_renameat
    } else if (nr == SYS_renameat) {
        done = hl_rename((int)a[0], (const char *)a[1], (int)a[2], (const char *)a[3], 0, &ret, &replaced);
#endif
#ifdef SYS_renameat2
    } else if (nr == SYS_renameat2) {
        done = hl_rename((int)a[0], (const char *)a[1], (int)a[2], (const char *)a[3], (unsigned int)a[4], &ret, &replaced);
#endif
    } else if (nr == SYS_fchmodat || nr == __NR_fchmodat2) {
        a[1] = (long)hl_before_attr((int)a[0], (const char *)a[1], nr == __NR_fchmodat2 && (a[3] & AT_SYMLINK_NOFOLLOW), (mode_t)a[2], NULL, 0, buf);
#if defined(__LP64__)
    } else if (nr == SYS_newfstatat && a[1] && *(const char *)a[1]) {
        a[1] = (long)hl_to_read((int)a[0], (const char *)a[1], (int)a[3] & AT_SYMLINK_NOFOLLOW, buf);
    } else if (nr == SYS_statx && a[1] && *(const char *)a[1]) {
        a[1] = (long)hl_to_read((int)a[0], (const char *)a[1], (int)a[2] & AT_SYMLINK_NOFOLLOW, buf);
    } else if (nr == SYS_utimensat && a[1]) {
        a[1] = (long)hl_before_attr((int)a[0], (const char *)a[1], (int)a[3] & AT_SYMLINK_NOFOLLOW, 0,
                                    a[2] ? (const struct timespec *)a[2] : now, !a[2], buf);
    } else if (nr == SYS_truncate) {
        a[0] = (long)hl_before_change(AT_FDCWD, (const char *)a[0], 0, buf);
#endif
    }
    (void)now;
    if (done) *r = ret == 0 ? 0 : -(long)errno;
    errno = saved_errno;
    return done;
}

// The names that are gone, once the kernel has removed or replaced them: gone[] is what hl_raw_gone() found before
static __attribute__((unused)) int hl_raw_gone(long nr, const long *a, dev_t *dev, ino_t *ino) {
    int dirfd = (int)a[0];
    const char *path = (const char *)a[1];
    if (nr == SYS_unlinkat) {
        if (a[2] & AT_REMOVEDIR) return 0;
#ifdef SYS_renameat
    } else if (nr == SYS_renameat) {
        dirfd = (int)a[2];
        path = (const char *)a[3];
#endif
#ifdef SYS_renameat2
    } else if (nr == SYS_renameat2 && a[4] == 0) {
        dirfd = (int)a[2];
        path = (const char *)a[3];
#endif
    } else {
        return 0;
    }
    return lookup_emulated_hardlink_at(dirfd, path, dev, ino);
}

static __attribute__((unused)) long hl_raw_after(long nr, const long *a, long r) {
    if (r < 0) return r;
    if (nr == SYS_openat) return hl_opened((int)r, (int)a[2]);
    if (nr == __NR_openat2) return hl_opened((int)r, (int)*(const uint64_t *)a[2]);
    return r;
}

// ---- link() -------------------------------------------------------------------------------

// Whether someone has the file open for writing: a program that made it, links it and goes on (F_RDLCK is
// refused then). SIGURG, which nobody waits for, instead of SIGIO should another program open it just now.
static int hl_is_written(int fd) {
#if defined(F_SETSIG) && defined(F_SETLEASE)
    int saved_errno = errno;
    fcntl(fd, F_SETSIG, SIGURG);
    int r = fcntl(fd, F_SETLEASE, F_RDLCK);
    int written = r != 0 && errno == EAGAIN;
    if (r == 0) fcntl(fd, F_SETLEASE, F_UNLCK);
    errno = saved_errno;
    return written;
#else
    (void)fd;
    return 0;
#endif
}

// The names of a group just linked: `old` (open as fd_old) is the group's own file at once when it is being
// written to, and the new name is known to the group
static void hl_linked(int fd_old, const struct stat *old, int fd_new, const struct stat *copy) {
    struct hl_where w;
    if (old->st_nlink == 0 || !g_hl_shared) return;
    int kind = hl_lookup(old, &w);
    if (kind == HL_COPY && hl_is_written(fd_old)) kind = hl_share_fd(fd_old, old, &w);
    if (kind != HL_HOLDER) return;
    char name[CORTEX_HLP_PATH];
    if (!hl_path_of_fd(fd_new, copy, name, sizeof(name))) return;
    cortex_hl_table_t *t = hl_table(0);
    int lock = hl_write_begin(t);
    long i = hl_find_locked(t, copy->st_dev, copy->st_ino);
    cortex_hlp_record_t *r = i >= 0 ? hlp_record(t->slots[i].rec) : NULL;
    if (r) {
        memcpy(r->other, name, strlen(name) + 1);
        r->other_ino = (uint64_t)copy->st_ino;
    }
    hl_write_end(t, lock);
}

// What is recorded of the file goes with it to the copy: extended attributes (setcap's are among them, fileops.c),
// but not SELinux's label and the like, and its owner (ids.c)
static void hl_copy_xattrs(int from, int to) {
    char names[1024], value[1024];
    long n = cortex_libc_syscall(SYS_flistxattr, from, names, sizeof(names));
    for (long i = 0; i < n; i += (long)strlen(names + i) + 1) {
        if (strncmp(names + i, "user.", 5) != 0) continue;
        long len = cortex_libc_syscall(SYS_fgetxattr, from, names + i, value, sizeof(value));
        if (len >= 0) cortex_libc_syscall(SYS_fsetxattr, to, names + i, value, len, 0);
    }
}

static void hl_copy_owner(const struct stat *old, int old_is_home, const struct stat *copy, int copy_is_home) {
    if (ids_app_mode() || (!ow_maybe_any() && old_is_home == copy_is_home)) return;
    uid_t uid = old->st_uid;
    gid_t gid = old->st_gid;
    ids_load_app();
    if (uid != __atomic_load_n(&g_app_uid, __ATOMIC_RELAXED)) return;
    present_owner_ex(&uid, &gid, (uint64_t)old->st_dev, (uint64_t)old->st_ino, old_is_home ? 1000 : 0, old_is_home ? 1000 : 0);
    ow_put_for((uint64_t)copy->st_dev, (uint64_t)copy->st_ino, uid, gid, copy_is_home ? 1000 : 0, copy_is_home ? 1000 : 0, 1);
}

// linkat()'s flags: AT_EMPTY_PATH links the file of olddirfd itself (an O_TMPFILE file made visible),
// AT_SYMLINK_FOLLOW links what a symbolic link points to; without it a link links the link.
static int cortex_emulate_hardlinkat_flags(int olddirfd, const char *rold, int newdirfd, const char *rnew, int flags) {
    if (!rold || !rnew) {
        errno = EINVAL;
        return -1;
    }
    char fd_path[64];
    int follow = (flags & AT_SYMLINK_FOLLOW) != 0;
    if ((flags & AT_EMPTY_PATH) && rold[0] == '\0') {
        if (olddirfd == AT_FDCWD) {
            errno = EPERM; // the working directory, a directory
            return -1;
        }
        snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%d", olddirfd);
        olddirfd = AT_FDCWD;
        rold = fd_path;
        follow = 1; // the link of /proc is the way to the file
    }
    int stat_flags = follow ? 0 : AT_SYMLINK_NOFOLLOW;
    struct stat st;
#ifdef CORTEX_HOST_TEST
    if (fstatat(olddirfd, rold, &st, stat_flags) != 0) {
        return -1;
    }
#else
    static int (*orig_fstatat)(int, const char *, struct stat *, int) = NULL;
    if (!orig_fstatat) orig_fstatat = (int (*)(int, const char *, struct stat *, int))cortex_next((void *)fstatat, "fstatat");
    if (orig_fstatat) {
        if (orig_fstatat(olddirfd, rold, &st, stat_flags) != 0) return -1;
    } else {
        if (fstatat(olddirfd, rold, &st, stat_flags) != 0) return -1;
    }
#endif
    if (S_ISDIR(st.st_mode)) {
        errno = EPERM;
        return -1;
    }
    // Who its owner is, before it is looked for under another name
    const int old_is_home = path_is_home_at(olddirfd, rold);
    char own[PATH_MAX];
    if (hl_shared_any() && S_ISREG(st.st_mode)) {
        const char *file = hl_to_read(olddirfd, rold, !follow, own);
        if (file == own && real_fstatat(AT_FDCWD, own, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            olddirfd = AT_FDCWD;
            rold = own;
        }
    }
    if (S_ISLNK(st.st_mode)) {
        // A link to a symbolic link is another symbolic link to the same place
        char target[PATH_MAX];
#ifdef CORTEX_HOST_TEST
        ssize_t n = readlinkat(olddirfd, rold, target, sizeof(target) - 1);
#else
        static ssize_t (*orig_readlinkat)(int, const char *, char *, size_t) = NULL;
        if (!orig_readlinkat) orig_readlinkat = (ssize_t (*)(int, const char *, char *, size_t))cortex_next((void *)readlinkat, "readlinkat");
        ssize_t n = orig_readlinkat ? orig_readlinkat(olddirfd, rold, target, sizeof(target) - 1) : -1;
#endif
        if (n < 0) return -1;
        target[n] = '\0';
#ifdef CORTEX_HOST_TEST
        return symlinkat(target, newdirfd, rnew);
#else
        static int (*orig_symlinkat)(const char *, int, const char *) = NULL;
        if (!orig_symlinkat) orig_symlinkat = (int (*)(const char *, int, const char *))cortex_next((void *)symlinkat, "symlinkat");
        return orig_symlinkat ? orig_symlinkat(target, newdirfd, rnew) : -1;
#endif
    }

    // A name that is there already is EEXIST, as for link(): O_EXCL below says it. It is never
    // removed first: lock files are made with link() precisely because it fails then (git's .lock,
    // lockfile, dotlockfile), and a lock taken over this way let two programs hold it.

#ifdef CORTEX_HOST_TEST
    int fd_new = openat(newdirfd, rnew, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777);
    if (fd_new < 0) return -1;
    int fd_old = openat(olddirfd, rold, O_RDONLY | O_CLOEXEC);
#else
    static int (*orig_openat)(int, const char *, int, ...) = NULL;
    if (!orig_openat) orig_openat = (int (*)(int, const char *, int, ...))cortex_next((void *)openat, "openat");
    int fd_new = orig_openat ? orig_openat(newdirfd, rnew, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777)
                             : openat(newdirfd, rnew, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777);
    if (fd_new < 0) return -1;
    int fd_old = orig_openat ? orig_openat(olddirfd, rold, O_RDONLY | O_CLOEXEC)
                             : openat(olddirfd, rold, O_RDONLY | O_CLOEXEC);
#endif
    if (fd_old < 0) {
        int err = errno;
        close(fd_new);
        unlinkat(newdirfd, rnew, 0);
        errno = err;
        return -1;
    }

    ssize_t sent = 0;
    int copy_failed = 0;
    while (sent < st.st_size) {
        ssize_t s = sendfile(fd_new, fd_old, NULL, (size_t)(st.st_size - sent));
        if (s > 0) {
            sent += s;
        } else {
            break;
        }
    }
    if (sent < st.st_size) {
        char cbuf[16384];
        ssize_t nread;
        while ((nread = read(fd_old, cbuf, sizeof(cbuf))) > 0) {
            ssize_t nwritten = 0;
            while (nwritten < nread) {
                ssize_t w = write(fd_new, cbuf + nwritten, nread - nwritten);
                if (w < 0) {
                    copy_failed = 1;
                    break;
                }
                nwritten += w;
            }
            if (copy_failed) break;
        }
        if (nread < 0) copy_failed = 1;
    }

    hl_copy_xattrs(fd_old, fd_new);
    fchmod(fd_new, st.st_mode & 0777);
    // A hard link shares the times of the original (tar, dpkg and make compare them).
    const struct timespec times[2] = { st.st_atim, st.st_mtim };
    futimens(fd_new, times);
    struct stat st_new;
    memset(&st_new, 0, sizeof(st_new));
#ifndef CORTEX_HOST_TEST
    static int (*orig_fstat)(int, struct stat *) = NULL;
    if (!orig_fstat) orig_fstat = (int (*)(int, struct stat *))cortex_next((void *)fstat, "fstat");
    if (orig_fstat) orig_fstat(fd_new, &st_new);
    else fstat(fd_new, &st_new);
#else
    fstat(fd_new, &st_new);
#endif

    if (copy_failed) {
        close(fd_old);
        close(fd_new);
        unlinkat(newdirfd, rnew, 0);
        errno = EIO;
        return -1;
    }

    // (A file without a name, of O_TMPFILE, gets its first one: there is nothing it is linked to)
    if (st.st_nlink > 0) register_emulated_hardlink(&st, &st_new);
    hl_copy_owner(&st, old_is_home, &st_new, path_is_home_at(newdirfd, rnew));
    hl_linked(fd_old, &st, fd_new, &st_new);
    close(fd_old);
    close(fd_new);
    return 0;
}

static inline int cortex_emulate_hardlinkat(int olddirfd, const char *rold, int newdirfd, const char *rnew) {
    return cortex_emulate_hardlinkat_flags(olddirfd, rold, newdirfd, rnew, 0);
}

static inline int cortex_emulate_hardlink(const char *rold, const char *rnew) {
    return cortex_emulate_hardlinkat(AT_FDCWD, rold, AT_FDCWD, rnew);
}
