// The code Cortex adds to a static Go program so that it sees the rootfs (see gosys_abi.h).
//
// Built freestanding (scripts/build-gosys.sh) as a flat, position-independent binary with no
// writable data, no libc and no relocations: the hook copies it into the program's file. It is
// entered from the one place where Go's system calls are made, in place of the "svc #0" of
// internal/runtime/syscall.Syscall6, with the registers of that call: arguments in x0 to x5,
// the number in x8 (passed again as the eighth argument). It returns what the kernel would, and it
// may use every register but x28 (the current goroutine), x29, x30 and sp, which it keeps.
//
// It does for Go what libcortex-hook.so does for C programs: maps absolute Ubuntu paths into the
// rootfs (the same rules as hook/paths.c), shortens the Unix socket paths that do not fit, shows
// the program the paths it expects from getcwd and /proc/self/exe, and starts Ubuntu programs
// through the rootfs's dynamic linker and env, which then go through the hook.

#include "../refused_calls.h"
#include "gosys_abi.h"

typedef int64_t i64;
typedef uint64_t u64;
typedef uint32_t u32;
typedef uint16_t u16;

#define AT_FDCWD (-100)
#define SLOT_PATH_A 0u
#define SLOT_PATH_B 4096u
#define SLOT_ARGV 8192u
#define SLOT_ENV 16384u
#define SLOT_PATH_CAP 4096u
#define ARGV_CAP 1000u   // entries of the argv array that starts a program
#define ENV_CAP 2000u

// The numbers of AArch64 Linux (the same for every kernel)
enum {
    NR_SETXATTR = 5, NR_LSETXATTR = 6, NR_GETXATTR = 8, NR_LGETXATTR = 9, NR_LISTXATTR = 11,
    NR_LLISTXATTR = 12, NR_REMOVEXATTR = 14, NR_LREMOVEXATTR = 15, NR_GETCWD = 17,
    NR_INOTIFY_ADD_WATCH = 27, NR_MKNODAT = 33, NR_MKDIRAT = 34, NR_UNLINKAT = 35, NR_SYMLINKAT = 36,
    NR_LINKAT = 37, NR_RENAMEAT = 38, NR_STATFS = 43, NR_TRUNCATE = 45, NR_FACCESSAT = 48,
    NR_CHDIR = 49, NR_CHROOT = 51, NR_FCHMODAT = 53, NR_FCHOWNAT = 54, NR_OPENAT = 56,
    NR_READLINKAT = 78, NR_NEWFSTATAT = 79, NR_UTIMENSAT = 88, NR_BIND = 200, NR_CONNECT = 203,
    NR_FCHOWN = 55, NR_FSTAT = 80, NR_EXECVE = 221, NR_NAME_TO_HANDLE_AT = 264, NR_RENAMEAT2 = 276, NR_STATX = 291,
    NR_OPENAT2 = 437, NR_FACCESSAT2 = 439, NR_FCHMODAT2 = 452,
};

__attribute__((section(".hdr"), used))
static const volatile struct gosys_hdr g_hdr = {
    .magic = { 'C', 'X', 'G', 'O', 'S', 'Y', 'S', '1' },
    .version = GOSYS_VERSION
};

// Filled by the patcher; the instructions that connect the call site to cxgo_entry
__attribute__((section(".thunks"), used))
static const volatile u32 g_thunks[GOSYS_THUNK_BYTES / 4];

__attribute__((section(".trailer"), used))
static const volatile struct gosys_trailer g_trailer = {
    .magic = { 'C', 'X', 'G', 'O', 'E', 'N', 'D', '1' },
    .version = GOSYS_VERSION
};

static inline const struct gosys_hdr *hdr(void) {
    const struct gosys_hdr *h = (const struct gosys_hdr *)&g_hdr;
    __asm__("" : "+r"(h)); // the compiler must not assume it knows the contents
    return h;
}

static inline const char *hstr(const struct gosys_hdr *h, u16 off) {
    return h->strings + off;
}

static inline i64 sc(i64 nr, i64 a0, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5) {
    register i64 x8 __asm__("x8") = nr;
    register i64 x0 __asm__("x0") = a0;
    register i64 x1 __asm__("x1") = a1;
    register i64 x2 __asm__("x2") = a2;
    register i64 x3 __asm__("x3") = a3;
    register i64 x4 __asm__("x4") = a4;
    register i64 x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory", "cc");
    return x0;
}

static u64 slen(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

static void mcopy(char *d, const char *s, u64 n) {
    for (u64 i = 0; i < n; i++) d[i] = s[i];
}

// Moves n bytes down (d < s)
static void mmove_down(char *d, const char *s, u64 n) {
    for (u64 i = 0; i < n; i++) d[i] = s[i];
}

static int pre(const char *path, const char *lit, u64 n) {
    for (u64 i = 0; i < n; i++)
        if (path[i] != lit[i]) return 0;
    return path[n] == '/' || path[n] == '\0';
}

// Whether path is the rootfs or in it
static int in_root(const struct gosys_hdr *h, const char *p) {
    u64 n = h->root_len;
    const char *root = hstr(h, h->root_off);
    if (n == 0) return 0;
    for (u64 i = 0; i < n; i++)
        if (p[i] != root[i]) return 0;
    return p[n] == '/' || p[n] == '\0';
}

// The length of the rootfs's other spelling that `p` starts with (/data/data/PKG for /data/user/0/PKG
// and the other way, hook/paths.c), or 0. The kernel answers getcwd() with either.
static u64 alias_len(const struct gosys_hdr *h, const char *p, u64 lim) {
    u64 rl = h->root_len;
    const char *root = hstr(h, h->root_off);
    const char *from, *to;
    u64 fl, tl;
    if (rl > 13 && root[0] == '/' && root[1] == 'd' && root[5] == '/' && root[6] == 'u') {
        from = "/data/user/0/"; fl = 13; to = "/data/data/"; tl = 11;
    } else if (rl > 11 && root[0] == '/' && root[1] == 'd' && root[5] == '/' && root[6] == 'd') {
        from = "/data/data/"; fl = 11; to = "/data/user/0/"; tl = 13;
    } else {
        return 0;
    }
    for (u64 i = 0; i < fl; i++)
        if (root[i] != from[i]) return 0;
    // p[i] past lim (a buffer that is not NUL-terminated) counts as its end
    for (u64 i = 0; i < tl; i++)
        if (i >= lim || p[i] != to[i]) return 0;
    for (u64 i = fl; i < rl; i++)
        if (tl + i - fl >= lim || p[tl + i - fl] != root[i]) return 0;
    u64 n = tl + rl - fl;
    return (n >= lim || p[n] == '/' || p[n] == '\0') ? n : 0;
}

// Android's own mounts and files, which must never be redirected into the rootfs (hook/paths.c)
static int is_host_path(const char *path) {
    switch (path[1]) {
    case 'a': return pre(path, "/apex", 5);
    case 'c': return pre(path, "/config", 7);
    case 'd': return pre(path, "/dev", 4) || pre(path, "/d", 2) || pre(path, "/data", 5);
    case 'l': return pre(path, "/linkerconfig", 13);
    case 'o': return pre(path, "/odm", 4) || pre(path, "/oem", 4);
    case 'p': return pre(path, "/proc", 5) || pre(path, "/product", 8);
    case 's': return pre(path, "/sbin/su", 8) || pre(path, "/su", 3) || pre(path, "/sys", 4) ||
                      pre(path, "/system", 7) || pre(path, "/system_ext", 11) ||
                      pre(path, "/sdcard", 7) || pre(path, "/storage", 8);
    case 'v': return pre(path, "/vendor", 7);
    default:  return 0;
    }
}

// An absolute Ubuntu path mapped into the rootfs: `path` itself when it needs no change, else buf
// (hook/paths.c rewrite_path_in_root). A result that would not fit is 0, for ENAMETOOLONG: it was the
// path unchanged, and the call then reached Android's own file of that name (/etc/..., /usr/...).
static const char *rw_path(const struct gosys_hdr *h, const char *path, char *buf, u64 cap) {
    if (path[0] != '/' || h->root_len == 0) return path;
    while (path[0] == '/' && path[1] == '/') path++;
    while (path[0] == '/' && path[1] == '.' && (path[2] == '/' || path[2] == '\0')) {
        if (path[2] == '/') {
            path += 2;
        } else {
            path = "/";
            break;
        }
    }
    u64 rl = h->root_len;
    const char *root = hstr(h, h->root_off);
    if (path[1] == '\0') {
        if (rl + 1 > cap) return 0;
        mcopy(buf, root, rl);
        buf[rl] = '\0';
        return buf;
    }
    if (in_root(h, path)) return path;
    u64 al = path[1] == 'd' ? alias_len(h, path, ~(u64)0) : 0;
    if (al) { // the rootfs, spelled the other way: the hook's spelling, so that execve() finds it in the rootfs
        u64 rest = slen(path + al);
        if (rl + rest + 1 > cap) return 0;
        mcopy(buf, root, rl);
        mcopy(buf + rl, path + al, rest + 1);
        return buf;
    }
    if (pre(path, "/dev/shm", 8)) {
        u64 rest = slen(path + 8);
        if (rl + 8 + rest + 1 > cap) return 0;
        mcopy(buf, root, rl);
        mcopy(buf + rl, "/tmp/shm", 8);
        mcopy(buf + rl + 8, path + 8, rest + 1);
        return buf;
    }
    if (is_host_path(path)) return path;
    u64 pl = slen(path);
    if (rl + pl + 1 > cap) return 0;
    mcopy(buf, root, rl);
    mcopy(buf + rl, path, pl + 1);
    return buf;
}

// Whether the rootfs is where the code was told it is. In root mode the program runs in a chroot of
// that very rootfs, where the real paths are the Ubuntu ones and the rootfs's own path does not
// exist: then nothing is mapped and the program works as any other. Looked at once for each process
// (the scratch memory starts as zero, and a forked child keeps what its parent found).
static int rewriting(const struct gosys_hdr *h) {
    volatile u32 *mode = (volatile u32 *)((char *)h + h->scratch_rel + 4);
    u32 m = *mode;
    if (m == 0) {
        m = sc(NR_FACCESSAT, AT_FDCWD, (i64)hstr(h, h->root_off), 0, 0, 0, 0) == 0 ? 1u : 2u;
        *mode = m;
    }
    return m == 1;
}

#define NO_SLOT 0xffffffffu
#define NR_SCHED_YIELD 124

// Who is making the call: the goroutine (x28 holds it, and the code is built not to touch x28). A
// goroutine makes one call at a time, and the vfork child that a goroutine makes runs with the same
// x28 as the goroutine does. (TPIDR_EL0 does not tell the threads of a Go program apart: its runtime
// leaves it unset without cgo.)
static inline u64 thread_tag(void) {
    u64 t;
    __asm__ volatile("mov %0, x28" : "=r"(t));
    return t;
}

// How many execve calls have not returned (state area, offset 8). One that works never does: it is
// made by a vfork child, and the slot its path was in stays marked as the goroutine's, which goes on
// when the child is gone (the same x28, a call of its own). Without this, goroutines that each
// started a program held a slot each for good, and after the sixty-fourth all the others waited.
static inline u32 *execs_on_their_way(const struct gosys_hdr *h) {
    return (u32 *)((char *)h + h->scratch_rel + 8);
}

static void count_down(u32 *count) {
    u32 n = __atomic_load_n(count, __ATOMIC_RELAXED);
    while (n != 0 && !__atomic_compare_exchange_n(count, &n, n - 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
}

// Gives back what this goroutine's vfork child left (see above). Every call looks at one counter
// for it; the list of slots is only looked through while an execve is on its way.
static void reclaim_left_slots(const struct gosys_hdr *h) {
    u32 *count = execs_on_their_way(h);
    if (__atomic_load_n(count, __ATOMIC_RELAXED) == 0) return;
    u64 *owner = (u64 *)((char *)h + h->scratch_rel + 64);
    u64 me = thread_tag() | 1;
    for (u32 i = 0; i < GOSYS_SLOTS; i++) {
        if (__atomic_load_n(&owner[i], __ATOMIC_RELAXED) != me) continue;
        __atomic_store_n(&owner[i], 0, __ATOMIC_RELEASE);
        count_down(count);
    }
}

// A slot for the call this goroutine is making; *held is its number, to give back when the call is
// done. Each slot has a word of its own that holds who has it (0: nobody), so that taking one is one
// compare-and-swap, and no other goroutine can ever mistake it for its own.
static char *take_slot(const struct gosys_hdr *h, u32 *held) {
    char *base = (char *)h + h->scratch_rel;
    u64 *owner = (u64 *)(base + 64);
    u64 me = thread_tag() | 1; // never 0
    u32 mine = NO_SLOT;
    // A slot of this goroutine that is still taken now (cxgo_entry gives back those of its vfork
    // children) is its own again
    for (u32 i = 0; i < GOSYS_SLOTS; i++) {
        if (__atomic_load_n(&owner[i], __ATOMIC_RELAXED) != me) continue;
        if (mine == NO_SLOT)
            mine = i;
        else
            __atomic_store_n(&owner[i], 0, __ATOMIC_RELEASE);
    }
    while (mine == NO_SLOT) {
        for (u32 i = 0; i < GOSYS_SLOTS && mine == NO_SLOT; i++) {
            u64 none = 0;
            if (__atomic_load_n(&owner[i], __ATOMIC_RELAXED) == 0 &&
                __atomic_compare_exchange_n(&owner[i], &none, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                mine = i;
        }
        if (mine == NO_SLOT) sc(NR_SCHED_YIELD, 0, 0, 0, 0, 0, 0); // all taken: the others finish soon
    }
    *held = mine;
    return base + GOSYS_STATE_SIZE + (u64)mine * GOSYS_SLOT_SIZE;
}

static void put_slot(const struct gosys_hdr *h, u32 held) {
    if (held == NO_SLOT) return;
    char *base = (char *)h + h->scratch_rel;
    __atomic_store_n((u64 *)(base + 64) + held, 0, __ATOMIC_RELEASE);
}

// A path as the program expects to see it, from one of the kernel's: the rootfs prefix removed.
// Returns the new length of the n bytes at buf (a path, not NUL-terminated unless `nul`).
static i64 unmap_prefix(const struct gosys_hdr *h, char *buf, i64 n, int nul) {
    u64 rl = h->root_len;
    const char *root = hstr(h, h->root_off);
    if (rl == 0 || n <= 0) return n;
    u64 end = (u64)n - (nul ? 1 : 0); // the path's own length
    int same = end >= rl;
    for (u64 i = 0; same && i < rl; i++)
        if (buf[i] != root[i]) same = 0;
    if (!same) {
        // the other spelling of the rootfs (getcwd() answers with the one the kernel resolved)
        u64 al = alias_len(h, buf, end);
        if (al == 0) return n;
        rl = al;
    }
    if (end == rl) { // exactly the rootfs
        buf[0] = '/';
        if (nul) {
            buf[1] = '\0';
            return 2;
        }
        return 1;
    }
    if (buf[rl] != '/') return n;
    mmove_down(buf, buf + rl, (u64)n - rl);
    return n - (i64)rl;
}

// ---- Who the program is, and who owns the files -------------------------------------------

// The length of the rootfs's path that the n bytes at p start with (either spelling), or 0
static u64 root_prefix(const struct gosys_hdr *h, const char *p, u64 n) {
    u64 rl = h->root_len;
    const char *root = hstr(h, h->root_off);
    if (rl == 0) return 0;
    int same = n >= rl && (n == rl || p[rl] == '/');
    for (u64 i = 0; same && i < rl; i++)
        if (p[i] != root[i]) same = 0;
    return same ? rl : alias_len(h, p, n);
}

#define SID_SC(nr, a, b, c, d, e, f) sc(nr, a, b, c, d, e, f)
#define SID_ROOT(p, n) root_prefix(hdr(), p, n)
#include "../static_ids.h"

_Static_assert(GOSYS_STATE_IDS >= 64 + 8 * GOSYS_SLOTS && GOSYS_STATE_IDS + sizeof(struct sid_state) <= GOSYS_STATE_SIZE,
               "the ids are in the state area, after the slots' owners");
_Static_assert(SID_TMP <= SLOT_ENV - SLOT_ARGV, "a slot has room for what static_ids.h needs");

#define NR_CLOSE 57
#define NR_READ 63

// The value of CORTEX_IDS in the environment the program started with, into out: 1 when it is there
__attribute__((noinline))
static int ids_in_environ(char *mem, char *out) {
    static const char key[] = "CORTEX_IDS=";
    static const char file[] = "/proc/self/environ";
    i64 fd = sc(NR_OPENAT, AT_FDCWD, (i64)file, 02000000 /* O_CLOEXEC */, 0, 0, 0);
    if (fd < 0) return 0;
    u64 k = 0, n = 0; // of the entry: how much of the key was there, how much of the value
    int found = 0;
    for (;;) {
        i64 r = sc(NR_READ, fd, (i64)mem, 8192, 0, 0, 0);
        if (r <= 0) break;
        for (i64 i = 0; i < r && !found; i++) {
            if (mem[i] == '\0') {
                found = k == sizeof(key) - 1;
                k = 0;
            } else if (k == sizeof(key) - 1) {
                if (n < SID_ENV_MAX - 1) out[n++] = mem[i];
            } else {
                k = k < sizeof(key) - 1 && mem[i] == key[k] ? k + 1 : sizeof(key);
            }
        }
        if (found) break;
    }
    sc(NR_CLOSE, fd, 0, 0, 0, 0, 0);
    out[n] = '\0';
    return found;
}

// What static_ids.h works with: the ids are read from the environment at the first question
__attribute__((noinline))
static struct sid ids_of(const struct gosys_hdr *h, char *slot) {
    struct sid c = { (struct sid_state *)((char *)h + h->scratch_rel + GOSYS_STATE_IDS), hstr(h, h->root_off), h->root_len, slot + SLOT_ARGV };
    if (!__atomic_load_n(&c.st->loaded, __ATOMIC_ACQUIRE)) {
        char *value = slot + SLOT_ENV + 8192;
        sid_load(c.st, ids_in_environ(slot + SLOT_ENV, value) ? value : 0);
    }
    return c;
}

__attribute__((noinline))
static i64 with_ids(const struct gosys_hdr *h, u32 *held, i64 nr, i64 a0, i64 a1, i64 a2) {
    struct sid_state *s = (struct sid_state *)((char *)h + h->scratch_rel + GOSYS_STATE_IDS);
    if (!__atomic_load_n(&s->loaded, __ATOMIC_ACQUIRE)) ids_of(h, take_slot(h, held));
    return sid_call(s, nr, a0, a1, a2);
}

// A call that has to do with the owners of files, its paths mapped: they are shown as the rootfs sees
// them, chown() records one, a file made by a program that is not root's is its user's, and the record
// of a file goes with the file (as cortex-exec.c cx_owned_call)
__attribute__((used, noinline))
static i64 owned_call(const struct gosys_hdr *h, char *slot, i64 nr, const i64 *a) {
    const struct sid c = ids_of(h, slot);
    const char *path = nr == NR_FSTAT || nr == NR_FCHOWN || nr == NR_SYMLINKAT ? 0 : (const char *)a[1];
    u64 dev, ino;
    int had = 0, makes = 0;
    switch (nr) {
    case NR_FCHOWNAT: return sid_chown(&c, a[0], path, (u32)a[2], (u32)a[3], a[4]);
    case NR_FCHOWN: return sid_chown(&c, a[0], 0, (u32)a[1], (u32)a[2], 0);
    case NR_UNLINKAT:
        had = sid_recorded(&c, a[0], path, &dev, &ino);
        break;
    case NR_RENAMEAT: case NR_RENAMEAT2:
        if (nr == NR_RENAMEAT || !(a[4] & 2 /* RENAME_EXCHANGE */)) had = sid_recorded(&c, a[2], (const char *)a[3], &dev, &ino);
        break;
    case NR_OPENAT:
        makes = sid_records_new(c.st) && sid_is_new(&c, a[0], path);
        break;
    case NR_MKNODAT: case NR_MKDIRAT: case NR_SYMLINKAT:
        makes = sid_records_new(c.st);
        break;
    default: break;
    }
    i64 r = sc(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (r < 0) return r;
    if (had) sid_record(&c, dev, ino, 0, 0, 0);
    if (makes) {
        if (nr == NR_OPENAT) sid_record_new(&c, r, 0);
        else if (nr == NR_SYMLINKAT) sid_record_new(&c, a[1], (const char *)a[2]);
        else sid_record_new(&c, a[0], path);
    }
    if (path && !path[0]) path = 0;
    if (nr == NR_FSTAT) sid_present_stat(&c, (void *)a[1], a[0], 0);
    else if (nr == NR_NEWFSTATAT) sid_present_stat(&c, (void *)a[2], a[0], path);
    else if (nr == NR_STATX) sid_present_statx(&c, (void *)a[4], a[0], path);
    return r;
}

// owned_call() on a stack in the slot: a goroutine's has a few hundred bytes left where Go makes its
// system calls. (Go handles its signals on a stack of their own, and takes a thread that is in code it
// does not know, as this one is, for one that cannot be stopped there.)
_Static_assert(SLOT_ENV - SLOT_ARGV - SID_TMP >= 3072, "room for the stack below SLOT_ENV");
static i64 with_owner(const struct gosys_hdr *h, char *slot, i64 nr, const i64 *a) {
    register i64 x0 __asm__("x0") = (i64)h;
    register i64 x1 __asm__("x1") = (i64)slot;
    register i64 x2 __asm__("x2") = nr;
    register i64 x3 __asm__("x3") = (i64)a;
    register i64 x4 __asm__("x4") = (i64)(slot + SLOT_ENV);
    __asm__ volatile("mov x19, sp\n\tmov sp, x4\n\tbl owned_call\n\tmov sp, x19"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4)
                     :
                     : "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x19", "x30",
                       "memory", "cc");
    return x0;
}

// ---- Unix sockets ------------------------------------------------------------------------

static void put_hex16(char *out, u64 v) {
    static const char digits[] = "0123456789abcdef";
    for (int i = 15; i >= 0; i--) {
        out[i] = digits[v & 15];
        v >>= 4;
    }
}

// bind() and connect() of a Unix socket with a path: mapped like hook/setup.c does, and hashed
// into /tmp when it does not fit the 108 bytes of sun_path (the same name, so a Go server and a
// program using the C library find each other)
static i64 with_sockaddr(const struct gosys_hdr *h, u32 *held, i64 nr, i64 a0, i64 a1, i64 a2) {
    const unsigned char *sa = (const unsigned char *)a1;
    if (!sa || a2 < 4 || a2 > 128 || sa[0] != 1 /* AF_UNIX */ || sa[1] != 0 || sa[2] != '/')
        return sc(nr, a0, a1, a2, 0, 0, 0);
    char *slot = take_slot(h, held);
    char *orig = slot + SLOT_PATH_A;
    u64 max = (u64)a2 - 2;
    if (max > 108) max = 108;
    mcopy(orig, (const char *)sa + 2, max);
    orig[max] = '\0';
    const char *rw = rw_path(h, orig, slot + SLOT_PATH_B, SLOT_PATH_CAP);
    if (!rw) return -36; // -ENAMETOOLONG
    u64 rl = slen(rw);
    char *out = slot + SLOT_ARGV;
    out[0] = 1;
    out[1] = 0;
    if (rl < 108) {
        mcopy(out + 2, rw, rl + 1);
        return sc(nr, a0, (i64)out, (i64)(2 + rl + 1), 0, 0, 0);
    }
    u64 hash = 14695981039346656037ULL;
    for (const char *p = rw; *p; p++) {
        hash ^= (unsigned char)*p;
        hash *= 1099511628211ULL;
    }
    u64 n = h->root_len;
    const char *root = hstr(h, h->root_off);
    if (n + 5 + 11 + 16 + 1 > 108) return sc(nr, a0, a1, a2, 0, 0, 0);
    mcopy(out + 2, root, n);
    mcopy(out + 2 + n, "/tmp/.ctx_sock_", 15);
    put_hex16(out + 2 + n + 15, hash);
    out[2 + n + 15 + 16] = '\0';
    return sc(nr, a0, (i64)out, (i64)(2 + n + 15 + 16 + 1), 0, 0, 0);
}

// ---- Starting programs -------------------------------------------------------------------

static int starts_with(const char *s, const char *lit) {
    for (u64 i = 0; lit[i]; i++)
        if (s[i] != lit[i]) return 0;
    return 1;
}

// A program of Android's gets the environment it expects, as from hook/env.c clean_env_for_system():
// without the hook and the rootfs's libraries, and with Android's directories in its PATH
static i64 exec_host(const struct gosys_hdr *h, char *slot, const char *p, i64 a1, char *const *envp) {
    (void)h;
    static const char android_path[] = "PATH=/system/bin:/system/xbin:/sbin:/vendor/bin";
    u32 envc = 0;
    while (envp && envp[envc]) envc++;
    if (envc + 2 > ENV_CAP) return sc(NR_EXECVE, (i64)p, a1, (i64)envp, 0, 0, 0);
    char **ne = (char **)(slot + SLOT_ENV);
    char *path_str = slot + SLOT_PATH_B;
    u32 n = 0;
    int has_path = 0;
    for (u32 i = 0; i < envc; i++) {
        char *e = envp[i];
        if (starts_with(e, "LD_PRELOAD=") || starts_with(e, "LD_LIBRARY_PATH=") || starts_with(e, "GLIBC_TUNABLES="))
            continue;
        if (starts_with(e, "PATH=")) {
            u64 len = slen(e);
            has_path = 1;
            if (len + sizeof(android_path) + 1 < SLOT_PATH_CAP) {
                mcopy(path_str, android_path, sizeof(android_path) - 1);
                path_str[sizeof(android_path) - 1] = ':';
                mcopy(path_str + sizeof(android_path), e + 5, len - 5 + 1);
                ne[n++] = path_str;
                continue;
            }
        }
        ne[n++] = e;
    }
    if (!has_path) ne[n++] = (char *)android_path;
    ne[n] = 0;
    return sc(NR_EXECVE, (i64)p, a1, (i64)ne, 0, 0, 0);
}

// execve(): a program of the rootfs is started as
//   <ld.so> --preload <hook> --library-path <dirs> <bash> -c 'exec -a "$0" "$@"' <argv0> <path> <args>...
// so that bash, a program of the rootfs with the hook loaded, starts it the way every program of
// Cortex is started (Ubuntu's dynamic programs through ld.so, scripts through their interpreter,
// static programs patched first), with the argv[0] the caller chose. Without bash it is env,
// which cannot set argv[0]. The path is passed as the caller wrote it.
__attribute__((noinline))
static i64 with_execve(const struct gosys_hdr *h, u32 *held, i64 a0, i64 a1, i64 a2) {
    const char *path = (const char *)a0;
    char *const *argv = (char *const *)a1;
    char *const *envp = (char *const *)a2;
    if (!path || path[0] == '\0') return sc(NR_EXECVE, a0, a1, a2, 0, 0, 0);

    char *slot = take_slot(h, held);
    const struct sid ids = ids_of(h, slot);
    const char *p = path[0] == '/' ? rw_path(h, path, slot + SLOT_PATH_A, SLOT_PATH_CAP) : path;
    if (!p) return -36; // -ENAMETOOLONG
    int wrap = h->ldso_len != 0 && h->runner_len != 0 && (path[0] != '/' || in_root(h, p));
    if (!wrap) {
        if (path[0] == '/' && !in_root(h, p)) return exec_host(h, slot, p, a1, envp);
        return sc(NR_EXECVE, (i64)p, a1, a2, 0, 0, 0);
    }

    // A program that is not there, or that is no program (no exec bit, a directory), is reported to
    // the caller as execve() does it: ld.so ran a file without its exec bit, and the call "worked"
    i64 r = sc(NR_FACCESSAT, AT_FDCWD, (i64)p, 0, 0, 0, 0);
    if (r < 0) return r;
    // (from the mode bits, as the hook's access() answers it: Android's policy refuses X_OK for every
    // file of the app's storage, the ones that run through ld.so included)
    unsigned char *st = (unsigned char *)(slot + SLOT_ENV);
    if (sc(NR_NEWFSTATAT, AT_FDCWD, (i64)p, (i64)st, 0, 0, 0) == 0) {
        u32 mode = *(u32 *)(st + 16); // st_mode (aarch64 struct stat)
        if ((mode & 0170000u) != 0100000u /* not S_IFREG */ || (mode & 0111u) == 0) return -13; // -EACCES
    }

    u32 argc = 0;
    while (argv && argv[argc]) argc++;
    if (argc + 12 > ARGV_CAP) return sc(NR_EXECVE, (i64)p, a1, a2, 0, 0, 0);

    // CORTEX_ROOT must reach env even when the caller built an environment of its own, and CORTEX_IDS
    // is what this program's ids are now, whatever the caller left there
    char *const *env = envp;
    u32 envc = 0;
    int has_root = 0, has_ids = 0;
    while (envp && envp[envc]) {
        if (starts_with(envp[envc], "CORTEX_ROOT=")) has_root = 1;
        if (starts_with(envp[envc], "CORTEX_IDS=")) has_ids = 1;
        envc++;
    }
    char *kv = slot + SLOT_PATH_B, *ids_kv = kv + 2048;
    int other_ids = sid_env(ids.st, ids_kv);
    if (!has_root || has_ids || other_ids) {
        if (envc + 3 > ENV_CAP) return sc(NR_EXECVE, (i64)p, a1, a2, 0, 0, 0);
        char **ne = (char **)(slot + SLOT_ENV);
        u32 k = 0;
        for (u32 i = 0; i < envc; i++)
            if (!starts_with(envp[i], "CORTEX_IDS=")) ne[k++] = envp[i];
        if (!has_root) {
            mcopy(kv, "CORTEX_ROOT=", 12);
            mcopy(kv + 12, hstr(h, h->root_off), (u64)h->root_len + 1);
            ne[k++] = kv;
        }
        if (other_ids) ne[k++] = ids_kv;
        ne[k] = 0;
        env = ne;
    }

    const char *ldso = hstr(h, h->ldso_off);
    char **v = (char **)(slot + SLOT_ARGV);
    u32 n = 0;
    v[n++] = (char *)ldso;
    if (h->hook_len) {
        v[n++] = (char *)"--preload";
        v[n++] = (char *)hstr(h, h->hook_off);
    }
    v[n++] = (char *)"--library-path";
    v[n++] = (char *)hstr(h, h->libs_off);
    v[n++] = (char *)hstr(h, h->runner_off);
    if (h->flags & GOSYS_FLAG_RUNNER_IS_BASH) {
        v[n++] = (char *)"-c";
        // "--": a program whose name starts with "-" is not an option of exec
        v[n++] = (char *)"exec -a \"$0\" -- \"$@\"";
        v[n++] = (argc > 0 && argv[0]) ? argv[0] : (char *)path;
    } else {
        v[n++] = (char *)"--";
    }
    // A name without a slash is a file of the working directory, as execve() takes it: bash's exec
    // and env would look it up in PATH, and started another program of that name
    const char *run = path;
    int has_slash = 0;
    for (const char *q = path; *q; q++)
        if (*q == '/') has_slash = 1;
    if (!has_slash) {
        u64 pl = slen(path);
        if (pl + 3 > SLOT_PATH_CAP) return -36; // -ENAMETOOLONG
        char *dot = slot + SLOT_PATH_A; // free: a relative path is not mapped
        dot[0] = '.';
        dot[1] = '/';
        mcopy(dot + 2, path, pl + 1);
        run = dot;
    }
    v[n++] = (char *)run;
    for (u32 i = 1; i < argc; i++) v[n++] = argv[i];
    v[n] = 0;
    i64 er = sc(NR_EXECVE, (i64)ldso, (i64)v, (i64)env, 0, 0, 0);
    if (er != -13 /* -EACCES */) return er;
    // Android refuses the files of the app's storage: through the runner, the one the environment
    // names first (the app's library directory changes with every update of the app), else the one
    // this code was given
    for (u32 i = 0; i < envc; i++) {
        const char *e = envp[i];
        static const char key[] = "CORTEX_EXEC_RUNNER=";
        u32 k = 0;
        while (k < sizeof(key) - 1 && e[k] == key[k]) k++;
        if (k == sizeof(key) - 1 && e[k] == '/') {
            i64 r2 = sc(NR_EXECVE, (i64)(e + k), (i64)v, (i64)env, 0, 0, 0);
            if (r2 != -2 /* -ENOENT */ && r2 != -13) return r2;
            break;
        }
    }
    if (h->exec_runner_len != 0) return sc(NR_EXECVE, (i64)hstr(h, h->exec_runner_off), (i64)v, (i64)env, 0, 0, 0);
    return er;
}

// ---- The entry ---------------------------------------------------------------------------

static int is_proc_version(const char *p) {
    static const char pv[] = "/proc/version";
    if (!p) return 0;
    for (u64 i = 0; i < sizeof(pv); i++)
        if (p[i] != pv[i]) return 0;
    return 1;
}

// Whether the n bytes at p name the runner: the one this code was given, or any file called
// libcortex-exec.so (the app's library directory is another one after every update of the app, and
// a program patched before it still has the old one written in it: Go found no GOROOT, #102)
static int is_runner(const struct gosys_hdr *h, const char *p, u64 n) {
    static const char base[] = "/libcortex-exec.so";
    const u64 bl = sizeof(base) - 1;
    u64 rl = h->exec_runner_len;
    if (rl != 0 && n == rl) {
        const char *runner = hstr(h, h->exec_runner_off);
        u64 i = 0;
        while (i < rl && p[i] == runner[i]) i++;
        if (i == rl) return 1;
    }
    if (n <= bl || p[0] != '/') return 0;
    for (u64 i = 0; i < bl; i++)
        if (p[n - bl + i] != base[i]) return 0;
    return 1;
}

// A program started through libcortex-exec.so (Android 10 and newer refuse to start the files of an
// app's storage directly) is, for the kernel, that library: /proc/self/exe names it, and Go found
// neither its GOROOT ("go: cannot find GOROOT directory: 'go' binary is trimmed") nor itself in
// os.Executable(). The kernel's /proc/self/auxv names the runner too (AT_EXECFN is the path given to
// execve()), so the program's path is taken where the hook gave it to the runner: CORTEX_EXEC_BIN in
// the environment the process started with (the runner drops it from the list, the text stays), or
// else argv[0] (the hook passes the full path there). A program of the rootfs's dynamic linker (Go
// with cgo, #101) was given to the runner as that linker: the program is then the first word after
// the linker's options ("ld.so --preload <hook> --library-path <dirs> <program> ..."). `buf` holds
// the n bytes readlink() gave; returns the new length.
static int is_ldso_name(const char *p, u64 n) {
    u64 b = 0;
    for (u64 i = 0; i < n; i++)
        if (p[i] == '/') b = i + 1;
    static const char ld[] = "ld-linux";
    if (n - b < sizeof(ld) - 1) return 0;
    for (u64 i = 0; i < sizeof(ld) - 1; i++)
        if (p[b + i] != ld[i]) return 0;
    return 1;
}

static int ldso_option_takes_value(const char *o) {
    // one string, NUL between the words: an array of pointers would need relocations
    static const char opts[] = "--library-path\0--preload\0--audit\0--argv0\0--inhibit-rpath\0"
                               "--glibc-hwcaps-prepend\0--glibc-hwcaps-mask\0";
    for (const char *w = opts; *w;) {
        u64 i = 0;
        while (w[i] && o[i] == w[i]) i++;
        if (!w[i] && o[i] == '\0') return 1;
        while (*w) w++;
        w++;
    }
    return 0;
}

static i64 exe_behind_runner(const struct gosys_hdr *h, const char *link, char *buf, i64 n, i64 bufsiz, char *slot, int *shown) {
    if (n <= 0 || !link || !slot) return n;
    // /proc/self/exe, or /proc/PID/exe of another program of Cortex's (#108): the directory of
    // its environ and cmdline
    char dir[32];
    u64 dl = 0;
    if ((pre(link, "/proc/self/exe", 14) && link[14] == '\0') ||
        (pre(link, "/proc/thread-self/exe", 21) && link[21] == '\0')) {
        mcopy(dir, "/proc/self/", 12);
        dl = 11;
    } else {
        if (!(link[0] == '/' && link[1] == 'p' && link[2] == 'r' && link[3] == 'o' && link[4] == 'c' && link[5] == '/')) return n;
        u64 i = 6;
        while (link[i] >= '0' && link[i] <= '9' && i < 16) i++;
        if (i == 6 || link[i] != '/' || link[i + 1] != 'e' || link[i + 2] != 'x' || link[i + 3] != 'e' || link[i + 4] != '\0') return n;
        mcopy(dir, link, i + 1);
        dl = i + 1;
    }
    if (!is_runner(h, buf, (u64)n) && !is_ldso_name(buf, (u64)n)) return n;
    char *mem = slot + SLOT_ENV;
    const i64 cap = 16384;
    for (int pass = 0; pass < 2; pass++) {
        char file[48];
        mcopy(file, dir, dl);
        mcopy(file + dl, pass == 0 ? "environ" : "cmdline", 8);
        i64 fd = sc(NR_OPENAT, AT_FDCWD, (i64)file, 0 /* O_RDONLY */ | 02000000 /* O_CLOEXEC */, 0, 0, 0);
        if (fd < 0) continue;
        i64 have = 0;
        const char *found = 0;
        u64 flen = 0;
        int done = 0, skip = 0;
        u32 idx = 0;
        for (;;) {
            i64 k = sc(NR_READ, fd, (i64)(mem + have), cap - have, 0, 0, 0);
            if (k > 0) have += k;
            int eof = k <= 0;
            // whole entries in mem[0..have)
            i64 s = 0;
            while (!found && !done) {
                i64 e = s;
                while (e < have && mem[e] != '\0') e++;
                if (e >= have && !eof) break; // cut entry: read more
                const char *ent = mem + s;
                if (pass == 0) {
                    if (e - s > 16 && pre(ent, "CORTEX_EXEC_BIN=", 16) && ent[16] == '/') {
                        if (is_ldso_name(ent + 16, (u64)(e - s - 16))) {
                            done = 1; // the dynamic linker: the program is in the command line
                        } else {
                            found = ent + 16;
                            flen = (u64)(e - s - 16);
                        }
                    }
                } else if (idx++ == 0) {
                    if (!is_ldso_name(ent, (u64)(e - s))) {
                        if (e > s && ent[0] == '/') {
                            found = ent;
                            flen = (u64)(e - s);
                        }
                        done = 1;
                    }
                } else if (skip) {
                    skip = 0;
                } else if (ent[0] == '-' && ent[1] == '-') {
                    skip = ldso_option_takes_value(ent);
                } else {
                    if (e > s && ent[0] == '/') {
                        found = ent;
                        flen = (u64)(e - s);
                    }
                    done = 1;
                }
                s = e + 1;
                if (s >= have) break;
            }
            if (found || eof || done) break;
            if (s == 0) {
                if (have < cap) continue; // a short read: the rest of the entry comes next
                // an entry longer than the buffer: skip it
                have = 0;
                continue;
            }
            if (s > have) s = have;
            for (i64 i = s; i < have; i++) mem[i - s] = mem[i];
            have -= s;
        }
        sc(NR_CLOSE, fd, 0, 0, 0, 0, 0);
        if (found && flen > 0) {
            // the path as the program sees it, then cut to its buffer (a cut path then fills the
            // buffer, and the caller asks again with a bigger one, as for any readlink)
            flen = (u64)unmap_prefix(h, (char *)found, (i64)flen, 0);
            *shown = 1;
            if (flen > (u64)bufsiz) flen = (u64)bufsiz;
            for (u64 i = 0; i < flen; i++) buf[i] = found[i];
            return (i64)flen;
        }
    }
    return n;
}

// Rewrites the path arguments `i1` and `i2` (an index into a[], -1: none) that are absolute, makes
// the call, and shows the program the paths it expects in what the call returns.
static i64 with_paths(const struct gosys_hdr *h, u32 *held, i64 nr, i64 *a, int i1, int i2) {
    char *slot = 0;
    int proc_link = 0;
    const char *orig_p = i1 >= 0 ? (const char *)a[i1] : 0;
    int idx[2] = { i1, i2 };
    for (int k = 0; k < 2; k++) {
        int i = idx[k];
        if (i < 0) continue;
        const char *p = (const char *)a[i];
        if (!p || p[0] != '/') continue;
        if (!slot) slot = take_slot(h, held);
        if (nr == NR_READLINKAT && k == 0 && pre(p, "/proc", 5)) proc_link = 1;
        const char *mapped = rw_path(h, p, slot + (k ? SLOT_PATH_B : SLOT_PATH_A), SLOT_PATH_CAP);
        if (!mapped) return -36; // -ENAMETOOLONG
        a[i] = (i64)mapped;
    }
    i64 r;
    switch (nr) {
    case NR_FSTAT: case NR_FCHOWN: case NR_FCHOWNAT: case NR_NEWFSTATAT: case NR_STATX: case NR_MKNODAT:
    case NR_MKDIRAT: case NR_SYMLINKAT: case NR_UNLINKAT: case NR_RENAMEAT: case NR_RENAMEAT2:
        if (!slot) slot = take_slot(h, held);
        r = with_owner(h, slot, nr, a);
        break;
    case NR_OPENAT:
        if ((a[2] & 0100 /* O_CREAT */) && a[1]) {
            if (!slot) slot = take_slot(h, held);
            r = with_owner(h, slot, nr, a);
            break;
        }
        // fall through
    default:
        r = sc(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    if (r < 0 && (r == -13 || r == -1 || r == -2) && is_proc_version(orig_p)) {
        // Android's SELinux blocks untrusted_app from proc_version: provide basic stat/access metadata.
        if (nr == NR_FACCESSAT || nr == NR_FACCESSAT2) {
            return (a[2] & 2 /* W_OK */) ? -13 : 0;
        }
        if (nr == NR_NEWFSTATAT && a[2]) {
            unsigned char *st = (unsigned char *)a[2];
            for (u64 j = 0; j < 128; j++) st[j] = 0;
            *(u32 *)(st + 16) = 0100444u; // st_mode: S_IFREG | 0444 (aarch64 struct stat)
            *(u32 *)(st + 20) = 1u;       // st_nlink
            *(i64 *)(st + 48) = 64;       // st_size
            *(u32 *)(st + 56) = 4096u;    // st_blksize
            return 0;
        }
    }
    int shown = 0;
    if (proc_link && r > 0 && r == a[3]) {
        // The buffer is full: the target, with the rootfs path in front, may have been cut off,
        // and cut shorter still once that is taken away it told the caller it had all of it (Go's
        // os.Readlink stops at a result shorter than its buffer, and found no GOROOT under a long
        // path). Read again into one large enough, then give the caller what fits.
        char *big = slot + SLOT_ARGV;
        const i64 big_cap = SLOT_ENV - SLOT_ARGV;
        i64 r2 = sc(nr, a[0], a[1], (i64)big, big_cap, 0, 0);
        if (r2 > 0 && r2 < big_cap) {
            r2 = exe_behind_runner(h, orig_p, big, r2, big_cap, slot, &shown);
            if (!shown) r2 = unmap_prefix(h, big, r2, 0);
            i64 m = r2 < a[3] ? r2 : a[3];
            char *out = (char *)a[2];
            for (i64 i = 0; i < m; i++) out[i] = big[i];
            return m;
        }
    }
    if (proc_link && r > 0) r = exe_behind_runner(h, orig_p, (char *)a[2], r, a[3], slot, &shown);
    if (proc_link && r > 0 && !shown) r = unmap_prefix(h, (char *)a[2], r, 0);
    return r;
}

// The call itself; a slot that it takes is given back by cxgo_entry
static i64 handle(const struct gosys_hdr *h, u32 *held, i64 nr, i64 a0, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5) {
    // System calls newer than Linux 5.1 (424 and up: pidfd_*, clone3, openat2, faccessat2, ...) may
    // be missing from Android's seccomp allowlist, and a call that it refuses kills a Go program with
    // SIGSYS ("SIGSYS: bad system call" in os/exec.LookPath, which uses faccessat2 for AT_EACCESS,
    // #85): the C library's code is patched the same way (hook/static_programs.c). Go falls back
    // from ENOSYS for each of them; faccessat2 without flags is the plain faccessat.
    if (nr >= 424 && nr < 512) {
        if (nr == NR_FACCESSAT2 && a3 == 0) {
            nr = NR_FACCESSAT;
        } else {
            return -38; // -ENOSYS
        }
    }
    // The older ones that no app may make. TypeScript 7's tsc asks for fanotify when it starts (#132)
    i64 refused = android_refused_call(nr);
    if (refused && rewriting(h) && sc(CORTEX_NR_PRCTL, CORTEX_PR_GET_SECCOMP, 0, 0, 0, 0, 0) != 0) return refused;
    if (nr == CORTEX_NR_ACCEPT && rewriting(h)) {
        nr = CORTEX_NR_ACCEPT4;
        a3 = 0;
    }
    i64 a[6] = { a0, a1, a2, a3, a4, a5 };
    switch (nr) {
    case NR_OPENAT: case NR_FACCESSAT: case NR_FACCESSAT2: case NR_FCHMODAT: case NR_FCHMODAT2:
    case NR_FCHOWNAT: case NR_NEWFSTATAT: case NR_STATX: case NR_READLINKAT: case NR_MKDIRAT:
    case NR_MKNODAT: case NR_UNLINKAT: case NR_UTIMENSAT: case NR_OPENAT2: case NR_NAME_TO_HANDLE_AT:
    case NR_INOTIFY_ADD_WATCH: case NR_CHDIR: case NR_CHROOT: case NR_STATFS: case NR_TRUNCATE:
    case NR_SETXATTR: case NR_LSETXATTR: case NR_GETXATTR: case NR_LGETXATTR: case NR_LISTXATTR:
    case NR_LLISTXATTR: case NR_REMOVEXATTR: case NR_LREMOVEXATTR: case NR_RENAMEAT: case NR_RENAMEAT2:
    case NR_LINKAT: case NR_SYMLINKAT: case NR_GETCWD: case NR_BIND: case NR_CONNECT: case NR_EXECVE:
    case NR_FSTAT: case NR_FCHOWN:
        // The calls that carry paths: not mapped where the rootfs is not in its own place (above)
        if (!rewriting(h)) return sc(nr, a0, a1, a2, a3, a4, a5);
        break;
    default:
        if (sid_is_id_call(nr) && rewriting(h)) return with_ids(h, held, nr, a0, a1, a2);
        return sc(nr, a0, a1, a2, a3, a4, a5);
    }
    switch (nr) {
    case NR_FSTAT: case NR_FCHOWN:
        return with_paths(h, held, nr, a, -1, -1);
    case NR_OPENAT: case NR_FACCESSAT: case NR_FACCESSAT2: case NR_FCHMODAT: case NR_FCHMODAT2:
    case NR_FCHOWNAT: case NR_NEWFSTATAT: case NR_STATX: case NR_READLINKAT: case NR_MKDIRAT:
    case NR_MKNODAT: case NR_UNLINKAT: case NR_UTIMENSAT: case NR_OPENAT2: case NR_NAME_TO_HANDLE_AT:
    case NR_INOTIFY_ADD_WATCH:
        return with_paths(h, held, nr, a, 1, -1);
    case NR_CHDIR: case NR_CHROOT: case NR_STATFS: case NR_TRUNCATE: case NR_SETXATTR:
    case NR_LSETXATTR: case NR_GETXATTR: case NR_LGETXATTR: case NR_LISTXATTR: case NR_LLISTXATTR:
    case NR_REMOVEXATTR: case NR_LREMOVEXATTR:
        return with_paths(h, held, nr, a, 0, -1);
    case NR_RENAMEAT: case NR_RENAMEAT2: case NR_LINKAT:
        return with_paths(h, held, nr, a, 1, 3);
    case NR_SYMLINKAT: // the target is data, only the link is a path
        return with_paths(h, held, nr, a, 2, -1);
    case NR_GETCWD: {
        i64 r = sc(nr, a0, a1, 0, 0, 0, 0);
        return r > 0 ? unmap_prefix(h, (char *)a0, r, 1) : r;
    }
    case NR_BIND: case NR_CONNECT:
        return with_sockaddr(h, held, nr, a0, a1, a2);
    case NR_EXECVE: {
        // Counted while it is on its way: when it works it does not return (see execs_on_their_way)
        u32 *count = execs_on_their_way(h);
        __atomic_fetch_add(count, 1, __ATOMIC_RELAXED);
        i64 r = with_execve(h, held, a0, a1, a2);
        count_down(count); // it did return: it failed, and cxgo_entry gives its slot back
        return r;
    }
    default:
        return sc(nr, a0, a1, a2, a3, a4, a5);
    }
}

// What a system call leaves in the registers that Go stores: x0, and x1, which the kernel does not touch
// (Go takes it for the second result, and compares it between the threads that all make a call)
struct cxgo_result { i64 r, x1; };

__attribute__((section(".text.cxgo_entry"), used, noinline))
struct cxgo_result cxgo_entry(i64 a0, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5, i64 unused, i64 nr) {
    (void)unused;
    const struct gosys_hdr *h = hdr();
    u32 held = NO_SLOT;
    reclaim_left_slots(h);
    i64 r = handle(h, &held, nr, a0, a1, a2, a3, a4, a5);
    put_slot(h, held);
    return (struct cxgo_result){ r, a1 };
}

// Where Go's calls without an error come (rawSyscallNoError, hook/go_programs.c): the arguments in x0 to
// x2, the number in x8, the way back in x17
__asm__(
    ".section .text.cxgo_noerr,\"ax\"\n"
    ".p2align 4\n"
    ".globl cxgo_noerr\n"
    ".hidden cxgo_noerr\n"
    ".type cxgo_noerr, %function\n"
    "cxgo_noerr:\n"
    "    hint #38\n" // bti jc
    "    mov x3, #0\n"
    "    mov x4, #0\n"
    "    mov x5, #0\n"
    "    stp x30, x17, [sp, #-16]!\n"
    "    mov x7, x8\n"
    "    bl cxgo_entry\n"
    "    ldp x30, x17, [sp], #16\n"
    "    br x17\n"
    ".size cxgo_noerr, .-cxgo_noerr\n"
    ".text\n");
