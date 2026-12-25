// Who a program is, and who owns a file, for the programs that make their system calls themselves:
// static and musl programs (cortex-exec.c) and static Go programs (gosys/gosys.c). It is what
// hook/ids.c does for the programs with a C library of the rootfs, by the same rules: CORTEX_IDS in the
// environment the program started with says who it is (without it, root), its calls that change the ids
// change that and nothing else, and files of the app have the owners the table says (owners_table.h).
//
// They got the kernel's answers: getuid() was the app's Android user (10234), a user /etc/passwd does
// not know, setuid() was refused or ended the program, and files belonged to that user too (#126).
//
// Freestanding: the includer gives the system calls, and memory for the state and for paths. AArch64.
//   SID_SC(nr, a0..a5)     a system call: its result, or -errno
//   SID_ROOT(path, n)      the length of the rootfs's path that the n bytes at path start with (in
//                          either spelling), or 0

#ifndef CORTEX_STATIC_IDS_H
#define CORTEX_STATIC_IDS_H

#include <stdint.h>
#include "owners_table.h"

#define SID_GROUPS 32u
#define SID_ENV_MAX 448u // "CORTEX_IDS=" and the longest list of ids
#define SID_TMP 4400u    // bytes of memory a call needs: a struct stat, then a path

#define SID_EPERM 1
#define SID_ENOENT 2
#define SID_EBADF 9
#define SID_EFAULT 14
#define SID_ENOTDIR 20
#define SID_EINVAL 22
#define SID_ELOOP 40

#define SID_FN static __attribute__((unused, noinline))

struct sid_who {
    uint32_t pid;            // the process these are the ids of (0: none)
    uint32_t id[2][3];       // the user's and the group's: real, effective, saved
    uint32_t n;              // 0: the one group of the default (the effective one)
    uint32_t groups[SID_GROUPS];
};

// Zero-filled memory of the process
struct sid_state {
    uint64_t lock;
    uint32_t app_uid, app_gid; // the app's own, the kernel's answer
    uint32_t wait;             // questions until the table's file is looked for again
    uint32_t loaded;
    uint64_t table;            // where the owners' table is mapped, 0: not (yet)
    // The program's ids, and those of a child that changed its own while it still used the memory of
    // its parent (vfork: posix_spawn and Go's os/exec change the ids of the program they start)
    struct sid_who who[2];
};

struct sid {
    struct sid_state *st;
    const char *root;
    uint64_t root_len;
    char *tmp; // SID_TMP bytes, 8-byte aligned
};

static inline uint64_t sid_len(const char *s) {
    uint64_t n = 0;
    while (s[n]) n++;
    return n;
}

static inline char *sid_put(char *d, const char *s, uint64_t n) {
    for (uint64_t i = 0; i < n; i++) d[i] = s[i];
    return d + n;
}

static inline char *sid_put_u32(char *d, uint32_t v) {
    uint32_t div = 1;
    while (v / div >= 10) div *= 10;
    for (; div; div /= 10) *d++ = (char)('0' + (v / div) % 10);
    return d;
}

// Compare and swap (0 -> v): 1 when it was 0. In assembly: the compilers' own may call a function of
// their runtime library, which this code does not have.
static inline int sid_claim(uint64_t *p, uint64_t v) {
    uint64_t old;
    uint32_t fail;
    __asm__ volatile("1: ldaxr %0, %2\n   cbnz %0, 2f\n   stlxr %w1, %3, %2\n   cbnz %w1, 1b\n2:"
                     : "=&r"(old), "=&r"(fail), "+Q"(*p) : "r"(v) : "memory", "cc");
    return old == 0;
}

static inline void sid_lock(struct sid_state *s) {
    uint32_t spins = 0;
    for (;;) {
        if (sid_claim(&s->lock, 1)) return;
        // held for a moment only: longer, and it is a copy of another process's (a fork while a
        // thread of the parent held it), which nobody here will give back
        if (++spins > 4000000u) return;
    }
}

static inline void sid_unlock(struct sid_state *s) {
    __atomic_store_n(&s->lock, 0, __ATOMIC_RELEASE);
}

// ---- Ids ---------------------------------------------------------------------------------

// ruid,euid,suid:rgid,egid,sgid[:group,group...] (hook/ids.c): 1 when it is one
SID_FN int sid_parse(const char *p, struct sid_who *w) {
    uint32_t n = 0;
    for (int part = 0; part < 3; part++) {
        for (;;) {
            if (*p < '0' || *p > '9') return 0;
            uint64_t v = 0;
            while (*p >= '0' && *p <= '9' && v <= 0xffffffffu) v = v * 10 + (uint64_t)(*p++ - '0');
            if (v > 0xffffffffu) return 0;
            if (part < 2) {
                if (n >= 3) return 0;
                w->id[part][n++] = (uint32_t)v;
            } else {
                if (n >= SID_GROUPS) return 0;
                w->groups[n++] = (uint32_t)v;
            }
            if (*p != ',') break;
            p++;
        }
        if (part == 2) {
            w->n = n;
            return *p == '\0';
        }
        if (n != 3) return 0;
        if (*p == '\0') return part == 1;
        if (*p++ != ':') return 0;
        n = 0;
    }
    return 0;
}

SID_FN void sid_zero(struct sid_who *w) {
    for (uint32_t i = 0; i < sizeof(*w) / 4; i++) ((volatile uint32_t *)w)[i] = 0;
}

// Once, before the first question: the ids in the environment (what follows "CORTEX_IDS=", or 0)
SID_FN void sid_load(struct sid_state *s, const char *value) {
    if (__atomic_load_n(&s->loaded, __ATOMIC_ACQUIRE)) return;
    sid_lock(s);
    if (!s->loaded) {
        struct sid_who *w = &s->who[0];
        s->app_uid = (uint32_t)SID_SC(174, 0, 0, 0, 0, 0, 0);
        s->app_gid = (uint32_t)SID_SC(176, 0, 0, 0, 0, 0, 0);
        sid_zero(w);
        if (value && !sid_parse(value, w)) sid_zero(w);
        w->pid = (uint32_t)SID_SC(172, 0, 0, 0, 0, 0, 0);
        __atomic_store_n(&s->loaded, 1u, __ATOMIC_RELEASE);
    }
    sid_unlock(s);
}

// The ids of this process: its own, or what it got from the process that made it
SID_FN const struct sid_who *sid_now(const struct sid_state *s, uint32_t *me) {
    const struct sid_who *a = &s->who[0], *b = &s->who[1];
    uint32_t bpid = __atomic_load_n(&b->pid, __ATOMIC_ACQUIRE);
    if (bpid == 0 && !me) return a;
    uint32_t pid = (uint32_t)SID_SC(172, 0, 0, 0, 0, 0, 0);
    if (me) *me = pid;
    if (bpid == 0 || a->pid == pid) return a;
    if (bpid == pid) return b;
    return (uint32_t)SID_SC(173, 0, 0, 0, 0, 0, 0) == a->pid ? a : b;
}

// The app's real user, which "cortex-api no-fakeroot" runs as: nothing is presented for it
static inline int sid_app_mode(const struct sid_state *s, const struct sid_who *w) {
    return w->id[0][1] != 0 && w->id[0][1] == s->app_uid;
}

SID_FN int sid_in_groups(const struct sid_who *w, uint32_t gid) {
    if (gid == w->id[1][1]) return 1;
    for (uint32_t i = 0; i < w->n; i++)
        if (w->groups[i] == gid) return 1;
    return 0;
}

// The calls that change ids, as the kernel does them for a process with these: 0, or -errno
SID_FN long sid_change(struct sid_state *s, long nr, long a0, long a1) {
    const uint32_t keep = 0xffffffffu;
    sid_lock(s);
    uint32_t me = 0;
    const struct sid_who *from = sid_now(s, &me);
    uint32_t root = from->id[0][1] == 0;
    long ret = 0;
    int g = nr == 143 || nr == 144 || nr == 149; // the group's
    const uint32_t *old = from->id[g];
    uint32_t want[3] = { keep, keep, keep };
    uint32_t n = 0;
    const uint32_t *list = (const uint32_t *)a1;
    int changes = 0;
    switch (nr) {
    case 144: case 146: // setgid setuid
        want[1] = (uint32_t)a0;
        if (root) want[0] = want[2] = (uint32_t)a0;
        break;
    case 143: case 145: // setregid setreuid
        want[0] = (uint32_t)a0;
        want[1] = (uint32_t)a1;
        // real: the real or the effective one
        if (!root && want[0] != keep && want[0] != old[0] && want[0] != old[1]) ret = -SID_EPERM;
        break;
    case 159: // setgroups
        n = (uint32_t)a0;
        if (n > 65536u) ret = -SID_EINVAL;
        else if (n > 0 && !list) ret = -SID_EFAULT;
        else if (!root) ret = -SID_EPERM;
        break;
    default: // setresuid setresgid: the third one is in a1's upper half (sid_call)
        want[0] = (uint32_t)a0;
        want[1] = (uint32_t)a1;
        want[2] = (uint32_t)((uint64_t)a1 >> 32);
        break;
    }
    if (nr != 159 && ret == 0) {
        for (int i = 0; i < 3 && ret == 0; i++) {
            if (want[i] == keep) continue;
            if (!root && want[i] != old[0] && want[i] != old[1] && want[i] != old[2]) ret = -SID_EPERM;
        }
        // setreuid: the saved one follows the effective one when the real one is set, or the
        // effective one is set to something other than the old real one
        if ((nr == 143 || nr == 145) && (want[0] != keep || (want[1] != keep && want[1] != old[0])))
            want[2] = want[1] != keep ? want[1] : old[1];
        for (int i = 0; i < 3; i++) changes |= want[i] != keep && want[i] != old[i];
    }
    if (ret == 0 && nr == 159) {
        if (n > SID_GROUPS) n = SID_GROUPS;
        // An empty list leaves the effective group (n = 0 would be the default: not changed)
        changes = from->n != (n ? n : 1u) || from->groups[0] != (n ? list[0] : from->id[1][1]);
        for (uint32_t i = 1; i < n && !changes; i++) changes = from->groups[i] != list[i];
    }
    if (ret == 0 && changes) {
        struct sid_who *to = (struct sid_who *)from;
        if (from->pid != me) {
            // A child: its own copy, so that the parent's stay when the memory is the parent's
            to = from == &s->who[0] ? &s->who[1] : &s->who[0];
            for (uint32_t i = 1; i < sizeof(*to) / 4; i++) ((volatile uint32_t *)to)[i] = ((const uint32_t *)from)[i];
            __atomic_store_n(&to->pid, me, __ATOMIC_RELEASE);
        }
        if (nr == 159) {
            to->n = n ? n : 1u;
            to->groups[0] = to->id[1][1];
            for (uint32_t i = 0; i < n; i++) to->groups[i] = list[i];
        } else {
            for (int i = 0; i < 3; i++)
                if (want[i] != keep) to->id[g][i] = want[i];
        }
    }
    sid_unlock(s);
    return ret;
}

static inline int sid_is_id_call(long nr) {
    switch (nr) {
    case 91:                                                            // capset
    case 143: case 144: case 145: case 146: case 147: case 148: case 149: case 150: case 151: case 152:
    case 158: case 159: case 174: case 175: case 176: case 177:
        return 1;
    default:
        return 0;
    }
}

// The answer to a call about the ids (sid_is_id_call); the state is loaded
SID_FN long sid_call(struct sid_state *s, long nr, long a0, long a1, long a2) {
    const struct sid_who *w = sid_now(s, 0);
    switch (nr) {
    case 174: return (long)w->id[0][0];
    case 175: return (long)w->id[0][1];
    case 176: return (long)w->id[1][0];
    case 177: return (long)w->id[1][1];
    case 151: return (long)w->id[0][1]; // setfsuid setfsgid: the old one, which follows the effective one
    case 152: return (long)w->id[1][1];
    case 148: case 150: {
        const uint32_t *id = w->id[nr == 150];
        if (!a0 || !a1 || !a2) return -SID_EFAULT;
        *(uint32_t *)a0 = id[0];
        *(uint32_t *)a1 = id[1];
        *(uint32_t *)a2 = id[2];
        return 0;
    }
    case 158: {
        uint32_t n = w->n ? w->n : 1u;
        if ((int)a0 < 0) return -SID_EINVAL;
        if ((int)a0 == 0) return (long)n;
        if ((uint32_t)a0 < n) return -SID_EINVAL;
        if (!a1) return -SID_EFAULT;
        for (uint32_t i = 0; i < n; i++) ((uint32_t *)a1)[i] = w->n ? w->groups[i] : w->id[1][1];
        return (long)n;
    }
    case 91: return w->id[0][1] == 0 ? 0 : -SID_EPERM; // capset: root's have no meaning here
    case 147: case 149: return sid_change(s, nr, a0, (long)(((uint64_t)(uint32_t)a2 << 32) | (uint32_t)a1));
    default: return sid_change(s, nr, a0, a1);
    }
}

// "CORTEX_IDS=..." for a program this process starts, into out (SID_ENV_MAX bytes): 0 when they are
// root's, and the variable is left out. The saved ids become the effective ones, as at every execve.
SID_FN int sid_env(const struct sid_state *s, char *out) {
    const struct sid_who *w = sid_now(s, 0);
    uint32_t any = 0;
    for (int g = 0; g < 2; g++) any |= w->id[g][0] | w->id[g][1];
    if (!any && (w->n == 0 || (w->n == 1 && w->groups[0] == 0))) return 0;
    char *p = sid_put(out, "CORTEX_IDS=", 11);
    for (int g = 0; g < 2; g++) {
        if (g) *p++ = ':';
        p = sid_put_u32(p, w->id[g][0]);
        *p++ = ',';
        p = sid_put_u32(p, w->id[g][1]);
        *p++ = ',';
        p = sid_put_u32(p, w->id[g][1]);
    }
    for (uint32_t i = 0; i < w->n; i++) {
        *p++ = i == 0 ? ':' : ',';
        p = sid_put_u32(p, w->groups[i]);
    }
    *p = '\0';
    return 1;
}

// ---- Owners ------------------------------------------------------------------------------

SID_FN char *sid_table_path(const struct sid *c) {
    char *path = c->tmp + 256;
    if (c->root_len == 0 || c->root_len + sizeof(CORTEX_OW_REL_PATH) > SID_TMP - 256) return 0;
    sid_put(sid_put(path, c->root, c->root_len), CORTEX_OW_REL_PATH, sizeof(CORTEX_OW_REL_PATH));
    return path;
}

static inline long sid_flock(long fd) {
    uint64_t fl[4] = { 1 /* F_WRLCK, SEEK_SET */, 0, 0, 0 };
    long r;
    do r = SID_SC(25, fd, 7 /* F_SETLKW */, (long)fl, 0, 0, 0);
    while (r == -4 /* -EINTR */);
    return r;
}

// The owners' table, mapped once: 0 while no process has made it (looked for again now and then), or
// made here (create)
SID_FN cortex_ow_table_t *sid_table(const struct sid *c, int create) {
    struct sid_state *s = c->st;
    uint64_t have = __atomic_load_n(&s->table, __ATOMIC_ACQUIRE);
    if (have) return (cortex_ow_table_t *)have;
    if (!create && s->wait > 0) {
        s->wait--;
        return 0;
    }
    s->wait = 256;
    char *path = sid_table_path(c);
    if (!path) return 0;
    if (create) {
        // var/lib/cortex: there in every rootfs, but a small one may lack it
        uint64_t end = c->root_len + sizeof(CORTEX_OW_REL_PATH) - 1;
        for (uint64_t i = c->root_len + 1; i < end; i++) {
            if (path[i] != '/') continue;
            path[i] = '\0';
            SID_SC(34, -100, (long)path, 0755, 0, 0, 0);
            path[i] = '/';
        }
    }
    long fd = SID_SC(56, -100, (long)path, 02000002 /* O_CLOEXEC | O_RDWR */ | (create ? 0100 : 0), 0600, 0, 0);
    if (fd < 0) return 0;
    long size = SID_SC(62, fd, 0, 2 /* SEEK_END */, 0, 0, 0);
    if (size < (long)CORTEX_OW_MAP_SIZE && create && SID_SC(46, fd, (long)CORTEX_OW_MAP_SIZE, 0, 0, 0, 0) == 0)
        size = (long)CORTEX_OW_MAP_SIZE;
    cortex_ow_table_t *t = 0;
    if (size >= (long)CORTEX_OW_MAP_SIZE) {
        long m = SID_SC(222, 0, (long)CORTEX_OW_MAP_SIZE, 3, 1 /* MAP_SHARED */, fd, 0);
        if (m > 0 || m < -4095) {
            t = (cortex_ow_table_t *)m;
            if (__atomic_load_n(&t->magic, __ATOMIC_ACQUIRE) != CORTEX_OW_MAGIC && create && sid_flock(fd) == 0 &&
                __atomic_load_n(&t->magic, __ATOMIC_ACQUIRE) != CORTEX_OW_MAGIC) {
                // A new file: its header (the rest of it is zero already)
                t->version = CORTEX_OW_VERSION;
                __atomic_store_n(&t->magic, CORTEX_OW_MAGIC, __ATOMIC_RELEASE);
            }
            if (__atomic_load_n(&t->magic, __ATOMIC_ACQUIRE) != CORTEX_OW_MAGIC || t->version != CORTEX_OW_VERSION) {
                SID_SC(215, m, (long)CORTEX_OW_MAP_SIZE, 0, 0, 0, 0);
                t = 0;
            } else if (!sid_claim(&s->table, (uint64_t)m)) {
                SID_SC(215, m, (long)CORTEX_OW_MAP_SIZE, 0, 0, 0, 0); // another thread was first
                t = (cortex_ow_table_t *)__atomic_load_n(&s->table, __ATOMIC_ACQUIRE);
            }
        }
    }
    SID_SC(57, fd, 0, 0, 0, 0, 0);
    return t;
}

SID_FN void sid_record(const struct sid *c, uint64_t dev, uint64_t ino, uint32_t uid, uint32_t gid, int set) {
    cortex_ow_table_t *t = sid_table(c, set);
    if (!t || (!set && __atomic_load_n(&t->used, __ATOMIC_RELAXED) == 0)) return;
    char *path = sid_table_path(c);
    long fd = path ? SID_SC(56, -100, (long)path, 02000002, 0, 0, 0) : -1;
    if (fd < 0) return;
    if (sid_flock(fd) == 0) { // without the lock another process could write too: no change then
        ow_table_begin(t);
        ow_table_put(t, dev, ino, uid, gid, set);
        ow_table_end(t);
    }
    SID_SC(57, fd, 0, 0, 0, 0, 0);
}

SID_FN int sid_under_home(const struct sid *c, const char *p, uint64_t n) {
    (void)c;
    uint64_t k = SID_ROOT(p, n);
    if (k == 0 || n < k + 5) return 0;
    const char *q = p + k;
    return q[0] == '/' && q[1] == 'h' && q[2] == 'o' && q[3] == 'm' && q[4] == 'e' && (n == k + 5 || q[5] == '/');
}

// Whether a name (as it is given to the kernel), or the open file dirfd when it is none, is under the
// rootfs's /home, whose files are user 1000's unless the table says otherwise (hook/ids.c)
SID_FN int sid_is_home(const struct sid *c, long dirfd, const char *path) {
    uint64_t n = 0;
    if (path) {
        for (; path[n]; n++)
            if (path[n] == '.' && path[n + 1] == '.') return 0;
        if (path[0] == '/') return sid_under_home(c, path, n);
    }
    char *link = c->tmp + 256;
    if ((int)dirfd == -100) sid_put(link, "/proc/self/cwd", 15);
    else if ((int)dirfd < 0) return 0;
    else *sid_put_u32(sid_put(link, "/proc/self/fd/", 14), (uint32_t)dirfd) = '\0';
    long r = SID_SC(78, -100, (long)link, (long)link, (long)(SID_TMP - 256), 0, 0);
    return r > 0 && r < (long)(SID_TMP - 256) && sid_under_home(c, link, (uint64_t)r);
}

// The owner a program sees for a file the kernel says is the app's
SID_FN void sid_present(const struct sid *c, uint32_t *uid, uint32_t *gid, uint64_t dev, uint64_t ino, long dirfd, const char *path) {
    struct sid_state *s = c->st;
    if (*uid != s->app_uid && *gid != s->app_gid) return;
    uint32_t u = 0, g = 0;
    cortex_ow_table_t *t = sid_table(c, 0);
    if (!t || !ow_table_get(t, dev, ino, &u, &g)) {
        if (sid_app_mode(s, sid_now(s, 0))) return;
        u = g = sid_is_home(c, dirfd, path) ? 1000u : 0u;
    }
    if (*uid == s->app_uid) *uid = u;
    if (*gid == s->app_gid) *gid = g;
}

// After a call that filled a struct stat (st), or a struct statx (sx)
static inline void sid_present_stat(const struct sid *c, void *st, long dirfd, const char *path) {
    char *b = (char *)st;
    sid_present(c, (uint32_t *)(b + 24), (uint32_t *)(b + 28), *(uint64_t *)b, *(uint64_t *)(b + 8), dirfd, path);
}

static inline uint64_t sid_makedev(uint32_t major, uint32_t minor) {
    return ((uint64_t)(major & 0xfffu) << 8) | ((uint64_t)(major & ~0xfffu) << 32) | (minor & 0xffu) | ((uint64_t)(minor & ~0xffu) << 12);
}

static inline void sid_present_statx(const struct sid *c, void *sx, long dirfd, const char *path) {
    char *b = (char *)sx;
    uint32_t mask = *(uint32_t *)b;
    if ((mask & 0x18u) != 0x18u) return; // STATX_UID and STATX_GID
    sid_present(c, (uint32_t *)(b + 20), (uint32_t *)(b + 24), sid_makedev(*(uint32_t *)(b + 136), *(uint32_t *)(b + 140)),
                *(uint64_t *)(b + 32), dirfd, path);
}

// The kernel's own answer into tmp: 0, or -errno (path 0: the open file dirfd)
static inline long sid_kernel_stat(const struct sid *c, long dirfd, const char *path, long flags) {
    return path ? SID_SC(79, dirfd, (long)path, (long)c->tmp, flags, 0, 0) : SID_SC(80, dirfd, (long)c->tmp, 0, 0, 0, 0);
}

// chown() and its relatives (path 0: the open file dirfd): the new owner is recorded, by the rules of
// hook/ids.c record_chown()
SID_FN long sid_chown(const struct sid *c, long dirfd, const char *path, uint32_t uid, uint32_t gid, long flags) {
    struct sid_state *s = c->st;
    if (path && path[0] == '\0' && (flags & 0x1000 /* AT_EMPTY_PATH */)) path = 0;
    long r = sid_kernel_stat(c, dirfd, path, flags & 0x100 /* AT_SYMLINK_NOFOLLOW */);
    if (r < 0) return r == -SID_ENOENT || r == -SID_ENOTDIR || r == -SID_ELOOP || r == -SID_EBADF ? r : 0;
    uint64_t dev = *(uint64_t *)c->tmp, ino = *(uint64_t *)(c->tmp + 8);
    uint32_t real = *(uint32_t *)(c->tmp + 24);
    uint32_t cur_u = real, cur_g = *(uint32_t *)(c->tmp + 28);
    sid_present(c, &cur_u, &cur_g, dev, ino, dirfd, path);
    uint32_t new_u = uid == 0xffffffffu ? cur_u : uid, new_g = gid == 0xffffffffu ? cur_g : gid;
    const struct sid_who *w = sid_now(s, 0);
    if (w->id[0][1] != 0) {
        int asks = uid != 0xffffffffu || gid != 0xffffffffu;
        if (asks && (cur_u != w->id[0][1] || new_u != cur_u || (new_g != cur_g && !sid_in_groups(w, new_g)))) return -SID_EPERM;
        if (sid_app_mode(s, w)) return 0;
    }
    if (real != s->app_uid || (new_u == cur_u && new_g == cur_g)) return 0;
    uint32_t def = sid_is_home(c, dirfd, path) ? 1000u : 0u;
    sid_record(c, dev, ino, new_u, new_g, !(new_u == def && new_g == def));
    return 0;
}

// Whether files this process makes are to be recorded as its user's
SID_FN int sid_records_new(const struct sid_state *s) {
    const struct sid_who *w = sid_now(s, 0);
    return (w->id[0][1] != 0 || w->id[1][1] != 0) && !sid_app_mode(s, w);
}

// Whether what an open with O_CREAT opens is not there yet
static inline int sid_is_new(const struct sid *c, long dirfd, const char *path) {
    return path && sid_kernel_stat(c, dirfd, path, 0) == -SID_ENOENT;
}

// A file this process just made is its user's (path 0: the open file dirfd)
SID_FN void sid_record_new(const struct sid *c, long dirfd, const char *path) {
    struct sid_state *s = c->st;
    if (sid_kernel_stat(c, dirfd, path, 0x100) < 0 || *(uint32_t *)(c->tmp + 24) != s->app_uid) return;
    uint64_t dev = *(uint64_t *)c->tmp, ino = *(uint64_t *)(c->tmp + 8);
    const struct sid_who *w = sid_now(s, 0);
    uint32_t def = sid_is_home(c, dirfd, path) ? 1000u : 0u, u = w->id[0][1], g = w->id[1][1];
    sid_record(c, dev, ino, u, g, !(u == def && g == def));
}

// The record of a name about to go (unlinkat, a rename over it): 1 and its key in *dev and *ino, for
// sid_record(..., 0) once it is gone
SID_FN int sid_recorded(const struct sid *c, long dirfd, const char *path, uint64_t *dev, uint64_t *ino) {
    cortex_ow_table_t *t = sid_table(c, 0);
    if (!path || !t || __atomic_load_n(&t->used, __ATOMIC_RELAXED) == 0) return 0;
    if (sid_kernel_stat(c, dirfd, path, 0x100) < 0) return 0;
    uint32_t u, g;
    *dev = *(uint64_t *)c->tmp;
    *ino = *(uint64_t *)(c->tmp + 8);
    return ow_table_get(t, *dev, *ino, &u, &g);
}

#endif
