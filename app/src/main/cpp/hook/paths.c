// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Path translation: Ubuntu paths (/usr, /etc, ...) mapped into the rootfs, Android's own mounts
// left alone, and the library directories of the rootfs.

// ---- Path translation -------------------------------------------------------------------
// Pure string functions (no syscalls), so tests/native can check them directly. They run on
// every file-system call, so they avoid snprintf and compute the rootfs prefix length once.

static char g_cortex_root[PATH_MAX] = {0};
static size_t g_cortex_root_len = 0;

static size_t cortex_append(char *out, size_t outsz, size_t used, const char *s, size_t len);

// The other spelling of the rootfs's path. Android reaches an app's data directory as both
// /data/user/0/PKG and /data/data/PKG: the app is told one (Context.getFilesDir(), CORTEX_ROOT),
// while the kernel can answer with the other (getcwd(), /proc/self/cwd, realpath(), where one of
// them is a symlink to the other). A path in the rootfs spelled the other way was taken for one of
// Android's: not mapped, and started without the exec runner, so "./script.sh" failed with "bad
// interpreter: Permission denied" and gcc could not start cc1 (#84). Both spellings mean the rootfs.
static char g_cortex_root_alias[PATH_MAX] = {0};
static size_t g_cortex_root_alias_len = 0;

static void cortex_set_root_alias(void) {
    static const char user0[] = "/data/user/0/";
    static const char data[] = "/data/data/";
    const char *from = NULL, *to = NULL;
    size_t from_len = 0;
    if (strncmp(g_cortex_root, user0, sizeof(user0) - 1) == 0) {
        from = user0; from_len = sizeof(user0) - 1; to = data;
    } else if (strncmp(g_cortex_root, data, sizeof(data) - 1) == 0) {
        from = data; from_len = sizeof(data) - 1; to = user0;
    }
    g_cortex_root_alias[0] = '\0';
    g_cortex_root_alias_len = 0;
    if (!from) return;
    size_t n = cortex_append(g_cortex_root_alias, sizeof(g_cortex_root_alias), 0, to, strlen(to));
    n = cortex_append(g_cortex_root_alias, sizeof(g_cortex_root_alias), n, g_cortex_root + from_len,
                      g_cortex_root_len - from_len);
    g_cortex_root_alias_len = n;
}

static void cortex_set_root(const char *root, size_t len) {
    if (!root) len = 0;
    if (len > sizeof(g_cortex_root) - 1) len = sizeof(g_cortex_root) - 1;
    if (len > 0) memcpy(g_cortex_root, root, len);
    g_cortex_root[len] = '\0';
    g_cortex_root_len = len;
    cortex_set_root_alias();
}

// Length of the rootfs prefix `p` starts with, in either spelling (followed by '/' or the end), or 0.
static size_t rootfs_prefix_len(const char *p) {
    if (!p || g_cortex_root_len == 0) return 0;
    if (strncmp(p, g_cortex_root, g_cortex_root_len) == 0 &&
        (p[g_cortex_root_len] == '/' || p[g_cortex_root_len] == '\0')) {
        return g_cortex_root_len;
    }
    if (g_cortex_root_alias_len > 0 && strncmp(p, g_cortex_root_alias, g_cortex_root_alias_len) == 0 &&
        (p[g_cortex_root_alias_len] == '/' || p[g_cortex_root_alias_len] == '\0')) {
        return g_cortex_root_alias_len;
    }
    return 0;
}

// `p` spelled with the rootfs's other path: the same path with CORTEX_ROOT's spelling in buf, else NULL.
static const char *rootfs_alias_to_root(const char *p, char *buf, size_t bufsz) {
    if (!p || g_cortex_root_alias_len == 0 || strncmp(p, g_cortex_root_alias, g_cortex_root_alias_len) != 0 ||
        (p[g_cortex_root_alias_len] != '/' && p[g_cortex_root_alias_len] != '\0')) {
        return NULL;
    }
    size_t n = cortex_append(buf, bufsz, 0, g_cortex_root, g_cortex_root_len);
    const char *rest = p + g_cortex_root_alias_len;
    cortex_append(buf, bufsz, n, rest, strlen(rest));
    return buf;
}

// Appends s[0..len) to out[0..used) and NUL-terminates, truncating like snprintf.
// Returns the new length.
static size_t cortex_append(char *out, size_t outsz, size_t used, const char *s, size_t len) {
    if (outsz == 0) return 0;
    size_t room = used < outsz - 1 ? outsz - 1 - used : 0;
    if (len > room) len = room;
    if (len > 0) memcpy(out + used, s, len);
    out[used + len] = '\0';
    return used + len;
}

// Copies the string src into out[0..outsz), truncated and NUL-terminated as strncpy() followed by
// out[outsz - 1] = '\0' leaves it, but writes only the bytes of the string: strncpy() fills the rest
// of a PATH_MAX buffer with zeros, 4 KB of writes for a path of 30 characters, and in a child that a
// shell has just forked every page written is a copy-on-write fault.
static size_t cortex_copy_cstr(char *out, size_t outsz, const char *src) {
    if (outsz == 0) return 0;
    size_t len = strnlen(src, outsz - 1);
    memcpy(out, src, len);
    out[len] = '\0';
    return len;
}

// Whether s starts with the n characters of lit (a short literal), as strncmp(s, lit, n) == 0.
// Inline: these checks run in every call that takes a path, mostly against paths that differ in
// their first characters, where a call into libc's strncmp() cost more than the comparison. It
// stops at the first difference, so a shorter s (its '\0' differs) is never read past.
static inline __attribute__((always_inline)) int cortex_has_prefix(const char *s, const char *lit, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] != lit[i]) return 0;
    }
    return 1;
}

static inline int is_path_prefix(const char *path, const char *prefix, size_t prefix_len) {
    if (!cortex_has_prefix(path, prefix, prefix_len)) return 0;
    return path[prefix_len] == '/' || path[prefix_len] == '\0';
}

static inline const char *get_rootfs_subpath(const char *target) {
    if (!target || g_cortex_root_len == 0) return NULL;
    // The rootfs is an absolute path: a target that differs in its first two characters cannot be in it
    if (g_cortex_root_len >= 2 && (target[0] != g_cortex_root[0] || target[1] != g_cortex_root[1])) return NULL;
    if (strncmp(target, g_cortex_root, g_cortex_root_len) == 0 &&
        (target[g_cortex_root_len] == '/' || target[g_cortex_root_len] == '\0')) {
        return target + g_cortex_root_len;
    }
    return NULL;
}

// Android's own mounts and files, which must never be redirected into the rootfs.
// `path` starts with '/'; a prefix can only match when its second character does.
static int is_android_host_path(const char *path) {
    switch (path[1]) {
    case 'a': return is_path_prefix(path, "/apex", 5);
    case 'c': return is_path_prefix(path, "/config", 7);
    case 'd': return is_path_prefix(path, "/dev", 4) || is_path_prefix(path, "/d", 2) ||
                     is_path_prefix(path, "/data", 5);
    case 'l': return is_path_prefix(path, "/linkerconfig", 13);
    case 'o': return is_path_prefix(path, "/odm", 4) || is_path_prefix(path, "/oem", 4);
    case 'p': return is_path_prefix(path, "/proc", 5) || is_path_prefix(path, "/product", 8);
    case 's': return strcmp(path, "/sbin/su") == 0 || strcmp(path, "/su") == 0 ||
                     is_path_prefix(path, "/sys", 4) || is_path_prefix(path, "/system", 7) ||
                     is_path_prefix(path, "/system_ext", 11) || is_path_prefix(path, "/sdcard", 7) ||
                     is_path_prefix(path, "/storage", 8);
    case 'v': return is_path_prefix(path, "/vendor", 7);
    default:  return 0;
    }
}

// A path the kernel refuses with ENAMETOOLONG, for an Ubuntu path whose rootfs path does not fit in
// the caller's buffer. Cutting it short instead (as before) named another file: rm of a long path
// that did not exist removed a file whose name began the same, and a write overwrote one. Its one
// component is longer than NAME_MAX, so a copy cut to any length past 256 is refused too.
static char g_too_long_path[PATH_MAX + 64];
static pthread_once_t g_too_long_once = PTHREAD_ONCE_INIT;

static void cortex_too_long_path_init(void) {
    memset(g_too_long_path + 1, 'x', sizeof(g_too_long_path) - 2);
    g_too_long_path[sizeof(g_too_long_path) - 1] = '\0';
    g_too_long_path[0] = '/';
}

static const char *cortex_too_long_path(void) {
    pthread_once(&g_too_long_once, cortex_too_long_path_init);
    return g_too_long_path;
}

static void normalize_path(char *path);

// Whether the ".." of the absolute path p go above "/" (counted by name: "/..", "/usr/../.."). The
// kernel would take them above the rootfs once the rootfs is put in front, to the app's own files and
// beyond: `ls /..` listed the app's data directory and `rm -rf /usr/../..` would have deleted it.
static int path_climbs_above_root(const char *p) {
    int depth = 0;
    const char *c = p;
    while (*c) {
        while (*c == '/') c++;
        if (!*c) break;
        const char *e = c;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - c);
        if (n == 2 && c[0] == '.' && c[1] == '.') {
            if (--depth < 0) return 1;
        } else if (!(n == 1 && c[0] == '.')) {
            depth++;
        }
        c = e;
    }
    return 0;
}

static const char *rewrite_path_in_root_checked(const char *path, char *buffer, size_t bufsize);

// Maps an absolute Ubuntu path into the rootfs. Returns `path` (possibly advanced past
// redundant leading "/" and "/." components) when it needs no change, else `buffer`.
static const char *rewrite_path_in_root(const char *path, char *buffer, size_t bufsize) {
    if (!path) return NULL;
    if (path[0] != '/' || g_cortex_root_len == 0) return path;
    if (strstr(path, "..") && path_climbs_above_root(path)) {
        // As at the real root, ".." of "/" is "/": the path is made without them, by name. Only such
        // a path: in any other the kernel follows the ".." itself, through links as it should.
        size_t len = strlen(path);
        if (len >= PATH_MAX) return cortex_too_long_path();
        char tmp[PATH_MAX];
        memcpy(tmp, path, len + 1);
        normalize_path(tmp);
        const char *r = rewrite_path_in_root_checked(tmp, buffer, bufsize);
        if (r == tmp) {
            size_t n = strlen(tmp);
            if (n >= bufsize) return cortex_too_long_path();
            memcpy(buffer, tmp, n + 1);
            return buffer;
        }
        return r;
    }
    return rewrite_path_in_root_checked(path, buffer, bufsize);
}

// The rootfs's /dev/shm (/tmp/shm), made at a process's first use of it when it is not there: "rm -rf
// /tmp/*" takes it away, and a program that finds none stops (Chromium, "Creating shared memory in
// /dev/shm/... failed"). dir is a path in it, or itself.
static void dev_shm_make(const char *dir) {
    static int looked = 0;
    if (__atomic_exchange_n(&looked, 1, __ATOMIC_RELAXED)) return;
    size_t n = g_cortex_root_len + 8;
    char shm[PATH_MAX];
    if (g_cortex_root_len == 0 || n >= sizeof(shm)) return;
    memcpy(shm, dir, n);
    shm[n] = '\0';
    int saved_errno = errno;
    if (cortex_libc_syscall(SYS_mkdirat, AT_FDCWD, shm, 01777) == 0)
        cortex_libc_syscall(SYS_fchmodat, AT_FDCWD, shm, 01777, 0);
    errno = saved_errno;
}

static const char *rewrite_path_in_root_checked(const char *path, char *buffer, size_t bufsize) {

    // Strip multiple redundant leading slashes: //foo -> /foo
    while (path[0] == '/' && path[1] == '/') {
        path++;
    }

    // Strip leading /./: /./boot -> /boot
    while (path[0] == '/' && path[1] == '.' && (path[2] == '/' || path[2] == '\0')) {
        if (path[2] == '/') {
            path += 2;
        } else {
            path = "/";
            break;
        }
    }

    // Root directory
    if (path[1] == '\0') {
        if (g_cortex_root_len >= bufsize) return cortex_too_long_path();
        cortex_append(buffer, bufsize, 0, g_cortex_root, g_cortex_root_len);
        return buffer;
    }

    // Already inside Cortex rootfs
    if (get_rootfs_subpath(path) != NULL) {
        return path;
    }
    // Inside it, spelled the other way (/data/data/PKG for /data/user/0/PKG): CORTEX_ROOT's spelling
    if (path[1] == 'd' && g_cortex_root_alias_len > 0 && strncmp(path, g_cortex_root_alias, g_cortex_root_alias_len) == 0 &&
        (path[g_cortex_root_alias_len] == '/' || path[g_cortex_root_alias_len] == '\0') &&
        g_cortex_root_len + strlen(path + g_cortex_root_alias_len) >= bufsize) {
        return cortex_too_long_path();
    }
    if (path[1] == 'd' && rootfs_alias_to_root(path, buffer, bufsize)) {
        return buffer;
    }

    // POSIX shared memory (/dev/shm) redirection to Cortex rootfs tmp/shm
    if (path[1] == 'd' && cortex_has_prefix(path, "/dev/shm", 8) && (path[8] == '/' || path[8] == '\0')) {
        if (g_cortex_root_len + 8 + strlen(path + 8) >= bufsize) return cortex_too_long_path();
        size_t n = cortex_append(buffer, bufsize, 0, g_cortex_root, g_cortex_root_len);
        n = cortex_append(buffer, bufsize, n, "/tmp/shm", 8);
        dev_shm_make(buffer);
        cortex_append(buffer, bufsize, n, path + 8, strlen(path + 8));
        return buffer;
    }

    // Real host Android kernel & system mounts
    if (is_android_host_path(path)) {
        return path;
    }

    // Any other absolute path belongs to Cortex rootfs (/boot, /media, /snap, /etc, /usr, ...)
    size_t path_len = strlen(path);
    if (g_cortex_root_len + path_len >= bufsize) return cortex_too_long_path();
    size_t n = cortex_append(buffer, bufsize, 0, g_cortex_root, g_cortex_root_len);
    cortex_append(buffer, bufsize, n, path, path_len);
    return buffer;
}

// On ENOENT, stat()/lstat()/readlink() retry /usr/bin <-> /bin and /usr/sbin <-> /sbin, for
// rootfs trees where bin and sbin are real directories. Returns 1 for the bin pair, 2 for the
// sbin pair (with the other spelling in `alt`), 0 when `sub` is in neither.
#define CORTEX_USRMERGE_BIN 1
#define CORTEX_USRMERGE_SBIN 2
static int usrmerge_alt_path(const char *sub, char *alt, size_t altsz) {
    const char *dir;
    const char *rest;
    int pair;
    if (cortex_has_prefix(sub, "/usr/bin/", 9)) {
        dir = "/bin/"; rest = sub + 9; pair = CORTEX_USRMERGE_BIN;
    } else if (cortex_has_prefix(sub, "/bin/", 5)) {
        dir = "/usr/bin/"; rest = sub + 5; pair = CORTEX_USRMERGE_BIN;
    } else if (cortex_has_prefix(sub, "/usr/sbin/", 10)) {
        dir = "/sbin/"; rest = sub + 10; pair = CORTEX_USRMERGE_SBIN;
    } else if (cortex_has_prefix(sub, "/sbin/", 6)) {
        dir = "/usr/sbin/"; rest = sub + 6; pair = CORTEX_USRMERGE_SBIN;
    } else {
        return 0;
    }
    size_t n = cortex_append(alt, altsz, 0, g_cortex_root, g_cortex_root_len);
    n = cortex_append(alt, altsz, n, dir, strlen(dir));
    cortex_append(alt, altsz, n, rest, strlen(rest));
    return pair;
}

// Whether postprocess_readlink() below can change a link's target of length target_len, read
// through linkpath: only a target that starts with the rootfs path (at least that long) or a relative
// one into /etc/alternatives. From a directory next to it under /etc that is at least
// "../alternatives" (15 characters), from /etc/alternatives itself any "../", and from anywhere else
// at least "../etc/alternatives" (19: the link is one directory below /, deeper ones need more).
// lstat() of a link reads it only then, to report its rewritten length; the links of /usr/lib
// (libssl.so.3 -> libssl.so.3.0.0 and the like, 15 to 18 characters) are not read a second time.
static int readlink_result_may_change(const char *linkpath, long long target_len) {
    // the shorter spelling of the rootfs counts as well (/data/data/PKG is two shorter than
    // /data/user/0/PKG: a link to it of a length between the two kept its prefix in lstat())
    size_t shortest = g_cortex_root_len;
    if (g_cortex_root_alias_len > 0 && g_cortex_root_alias_len < shortest) shortest = g_cortex_root_alias_len;
    if (shortest > 0 && target_len >= (long long)shortest) return 1;
    if (!linkpath || linkpath[0] != '/') return 0;
    if (strncmp(linkpath, "/etc/alternatives", 17) == 0) return target_len >= 2;
    // "/usr/../etc/x", "//etc/x": where the link is is not read off the start of such a path
    if (strncmp(linkpath, "/etc/", 5) == 0 || strstr(linkpath, "/..") || strstr(linkpath, "//")) return target_len >= 15;
    return target_len >= 19;
}

// Helper for path normalization
static void normalize_path(char *path) {
    if (!path || !*path) return;
    int is_abs = (path[0] == '/');
    char *stack[512];
    int top = 0;

    char tmp[4096];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';

    char *saveptr = NULL;
    char *tok = strtok_r(tmp, "/", &saveptr);
    while (tok) {
        if (strcmp(tok, ".") == 0) {
            // ignore
        } else if (strcmp(tok, "..") == 0) {
            if (top > 0) top--;
        } else {
            if (top < 512) stack[top++] = tok;
        }
        tok = strtok_r(NULL, "/", &saveptr);
    }

    char *dst = path;
    if (is_abs) *dst++ = '/';
    for (int i = 0; i < top; i++) {
        size_t len = strlen(stack[i]);
        memcpy(dst, stack[i], len);
        dst += len;
        if (i + 1 < top) *dst++ = '/';
    }
    if (dst == path && is_abs) *dst++ = '/';
    *dst = '\0';
}

// Whether this program was made with Bun (bun itself, and the single executables of opencode, Kilo,
// Claude Code...). Bun opens files and directories with system calls of its own, which the hook does
// not see, while it asks the C library (and so the hook) for the working directory: "/home/cortex",
// the path the hook shows for $CORTEX_ROOT/home/cortex, is a directory that does not exist for those
// calls ("LocationNotFoundError: Location not found: /home" in opencode 2). Such a program is given
// the real path of its working directory instead, which exists for both. Bun's programs are known by
// the versions of the symbols they export, "BUN_1.2" and the like, in the program's own dynamic
// section (in memory, no file is read). The answer is found once per process.
#include <link.h>
static int bun_program_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    int *found = (int *)data;
    const ElfW(Dyn) *dyn = NULL;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        // The type is the first field of an entry. It is not read by its name: <resolv.h> defines
        // p_type as a name of its own (__p_type), which renames the field when <elf.h> comes later.
        uint32_t type;
        memcpy(&type, &info->dlpi_phdr[i], sizeof(type));
        if (type == PT_DYNAMIC) {
            dyn = (const ElfW(Dyn) *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) return 1;
    uintptr_t strtab = 0, verdef = 0;
    size_t verdefnum = 0;
    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; d++) {
        if (d->d_tag == DT_STRTAB) strtab = d->d_un.d_ptr;
        else if (d->d_tag == DT_VERDEF) verdef = d->d_un.d_ptr;
        else if (d->d_tag == DT_VERDEFNUM) verdefnum = d->d_un.d_val;
    }
    if (!strtab || !verdef || verdefnum == 0 || verdefnum > 64) return 1;
    // ld.so relocates these entries of the dynamic section in place, but not on every architecture
    if (strtab < info->dlpi_addr) strtab += info->dlpi_addr;
    if (verdef < info->dlpi_addr) verdef += info->dlpi_addr;
    const char *vd = (const char *)verdef;
    for (size_t i = 0; i < verdefnum; i++) {
        const ElfW(Verdef) *v = (const ElfW(Verdef) *)vd;
        if (v->vd_version != 1) break;
        if (v->vd_cnt > 0) {
            const ElfW(Verdaux) *a = (const ElfW(Verdaux) *)(vd + v->vd_aux);
            const char *name = (const char *)strtab + a->vda_name;
            if (name[0] == 'B' && name[1] == 'U' && name[2] == 'N' && name[3] == '_') {
                *found = 1;
                break;
            }
        }
        if (v->vd_next == 0) break;
        vd += v->vd_next;
    }
    return 1; // the first object is the program; the libraries do not matter
}

static int cortex_is_bun_program(void) {
    static int cached = -1;
    int c = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (c >= 0) return c;
    int found = 0;
    dl_iterate_phdr(bun_program_cb, &found);
    __atomic_store_n(&cached, found, __ATOMIC_RELAXED);
    return found;
}

// Set when the system calls of a program made with Bun were made to map paths as the hook does
// (bun_syscalls.c): the program then sees the paths of the rootfs as every other program does.
static int g_bun_syscalls_mapped = 0;

// Whether this program is given real paths: one made with Bun whose own calls do not map them
static int cortex_bun_real_paths(void) {
    return !__atomic_load_n(&g_bun_syscalls_mapped, __ATOMIC_RELAXED) && cortex_is_bun_program();
}

// /proc/self/fd/N, /proc/thread-self/fd/N and /proc/PID/fd/N: the real path of an open file. A program
// that finds a path this way (Bun and Zig programs do: their realpath() is an open and a readlink of
// this) goes on with system calls of its own, which the hook does not see, so a path inside the rootfs
// has to keep its real beginning there: "/home" for $CORTEX_ROOT/home is a path that does not exist
// for them ("ENOENT, realpath '/home'" in Kilo). It is what getcwd() answers, too. Not in a program
// made with Bun whose calls were made to map paths (bun_syscalls.c): it gets the paths of the rootfs.
static int is_proc_fd_link(const char *path) {
    if (!path || strncmp(path, "/proc/", 6) != 0) return 0;
    const char *p = path + 6;
    if (strncmp(p, "self/", 5) == 0) {
        p += 5;
    } else if (strncmp(p, "thread-self/", 12) == 0) {
        p += 12;
    } else {
        if (*p < '0' || *p > '9') return 0;
        while (*p >= '0' && *p <= '9') p++;
        if (*p != '/') return 0;
        p++;
    }
    // cwd, the working directory, in a program made with Bun (see cortex_bun_real_paths())
    if (strcmp(p, "cwd") == 0) return cortex_bun_real_paths();
    // fd/N and nothing after it: a path beneath the link goes through it to somewhere else
    if (strncmp(p, "fd/", 3) != 0) return 0;
    // A program made with Bun whose calls map paths sees them as the rest of the system does
    if (__atomic_load_n(&g_bun_syscalls_mapped, __ATOMIC_RELAXED)) return 0;
    p += 3;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') p++;
    return *p == '\0';
}

static ssize_t postprocess_readlink(const char *linkpath, char *buf, ssize_t ret, size_t bufsiz) {
    if (ret <= 0) return ret;

    // 1. Strip g_cortex_root if target starts with it
    if (g_cortex_root_len > 0 && !is_proc_fd_link(linkpath)) {
        size_t rlen = g_cortex_root_len;
        const char *prefix = g_cortex_root;
        // the other spelling of the rootfs (/data/data/PKG for /data/user/0/PKG) is stripped as well
        if (g_cortex_root_alias_len > 0 && (size_t)ret >= g_cortex_root_alias_len &&
            memcmp(buf, g_cortex_root_alias, g_cortex_root_alias_len) == 0 &&
            ((size_t)ret == g_cortex_root_alias_len || buf[g_cortex_root_alias_len] == '/')) {
            rlen = g_cortex_root_alias_len;
            prefix = g_cortex_root_alias;
        }
        if ((size_t)ret >= rlen && memcmp(buf, prefix, rlen) == 0 &&
            ((size_t)ret == rlen || buf[rlen] == '/')) {
            size_t new_len = ret - rlen;
            if (new_len == 0) {
                buf[0] = '/';
                return 1;
            } else {
                memmove(buf, buf + rlen, new_len);
                return (ssize_t)new_len;
            }
        }
    }

    // 2. Normalize relative alternatives links. The result can only start with /etc/alternatives
    // (or the link be in it) when "alternatives" is in the target or in the link's own path: the
    // normalized path is made of their components. Most relative links have neither (the ones of
    // /usr/lib and /usr/share/doc), and these skip the copies and the normalization, which were a
    // tenth of what "cp -a" of a tree of them cost.
    if (linkpath && linkpath[0] == '/' && (size_t)ret < PATH_MAX && ret >= 2 && buf[0] == '.' && buf[1] == '.' &&
        (memmem(buf, (size_t)ret, "alternatives", 12) != NULL || strstr(linkpath, "alternatives") != NULL)) {
        char link_copy[PATH_MAX];
        memcpy(link_copy, buf, ret);
        link_copy[ret] = '\0';

        if (strncmp(link_copy, "..", 2) == 0) {
            char parent[PATH_MAX];
            snprintf(parent, sizeof(parent), "%s", linkpath);
            char *last_slash = strrchr(parent, '/');
            if (last_slash) {
                if (last_slash == parent) {
                    *(last_slash + 1) = '\0';
                } else {
                    *last_slash = '\0';
                }
            }
            char combined[PATH_MAX * 2];
            snprintf(combined, sizeof(combined), "%s/%s", parent, link_copy);
            normalize_path(combined);

            if (strncmp(combined, "/etc/alternatives", 17) == 0 ||
                strncmp(linkpath, "/etc/alternatives", 17) == 0) {
                size_t clen = strlen(combined);
                if (clen <= bufsiz) {
                    memcpy(buf, combined, clen);
                    return (ssize_t)clen;
                }
            }
        }
    }

    return ret;
}

// Android's SELinux label, which the xattr hooks keep away from Ubuntu programs.
static const char k_selinux_xattr[] = "security.selinux";

static int is_selinux_xattr(const char *name) {
    return name != NULL && strcmp(name, k_selinux_xattr) == 0;
}

// Removes "security.selinux" from a listxattr() result (NUL-separated names); returns the new length.
static ssize_t drop_selinux_xattr(char *list, ssize_t len) {
    if (!list || len <= 0) return len;
    ssize_t out = 0;
    ssize_t i = 0;
    while (i < len) {
        size_t name_len = strnlen(list + i, (size_t)(len - i));
        ssize_t entry = (ssize_t)name_len + 1;
        if (entry > len - i) entry = len - i;
        if (name_len != sizeof(k_selinux_xattr) - 1 || memcmp(list + i, k_selinux_xattr, name_len) != 0) {
            memmove(list + out, list + i, (size_t)entry);
            out += entry;
        }
        i += entry;
    }
    return out;
}

// Library directories of the rootfs, in the order ld.so searches them. ld.so tries every
// directory for every library, so the multiarch ones that hold nearly all libraries come first
// (as in glibc's own default order). Keep in sync with Environment.kt, 00-env.sh and su.sh.
static const char *const k_rootfs_lib_dirs[] = {
    "/lib/aarch64-linux-gnu", "/usr/lib/aarch64-linux-gnu",
    "/lib/arm-linux-gnueabihf", "/usr/lib/arm-linux-gnueabihf",
    "/lib", "/usr/lib", "/usr/local/lib",
    "/usr/lib/systemd", "/lib/systemd",
    "/usr/lib/aarch64-linux-gnu/systemd", "/lib/aarch64-linux-gnu/systemd",
    "/usr/lib/arm-linux-gnueabihf/systemd", "/lib/arm-linux-gnueabihf/systemd",
};

// Whether the ':'-separated list holds the directory dir[0..dir_len) as one of its entries.
static int lib_dir_list_has(const char *list, const char *dir, size_t dir_len) {
    if (!list) return 0;
    for (const char *p = list; *p;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == dir_len && memcmp(p, dir, len) == 0) return 1;
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

// Appends the rootfs library directories as a ':'-separated list (with a leading ':' when
// `separate` is set), leaving out those that `have` (a list too, or NULL) names already: the
// caller's LD_LIBRARY_PATH is usually this very list, and ld.so spends time on every directory of
// the list it is given, in every program that is started, and tries it again for each library that
// is not found. Returns the new length.
#define CORTEX_N_ROOTFS_LIB_DIRS (sizeof(k_rootfs_lib_dirs) / sizeof(k_rootfs_lib_dirs[0]))
_Static_assert(CORTEX_N_ROOTFS_LIB_DIRS <= 32, "rootfs_lib_dirs_in_list() keeps one bit per directory");

// Which rootfs library directories the ':'-separated list names (bit i for k_rootfs_lib_dirs[i]),
// read in one pass. It runs before every exec of a rootfs program, where the caller's
// LD_LIBRARY_PATH is usually all of them: looking each one up in the whole list was 13 passes over
// it, a directory string built for each, about a quarter of what the hook did for a posix_spawn().
static unsigned rootfs_lib_dirs_in_list(const char *list) {
    unsigned mask = 0;
    if (!list) return 0;
    const size_t rl = g_cortex_root_len;
    for (const char *p = list; *p;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > rl && memcmp(p, g_cortex_root, rl) == 0 && p[rl] == '/') {
            const char *rel = p + rl;
            size_t rel_len = len - rl;
            for (size_t i = 0; i < CORTEX_N_ROOTFS_LIB_DIRS; i++) {
                const char *d = k_rootfs_lib_dirs[i];
                // strncmp() stops at the end of d, so a shorter d is never read past
                if (!(mask & (1u << i)) && strncmp(d, rel, rel_len) == 0 && d[rel_len] == '\0') {
                    mask |= 1u << i;
                    break;
                }
            }
        }
        if (!end) break;
        p = end + 1;
    }
    return mask;
}

static size_t append_rootfs_lib_dirs_missing_from(char *out, size_t outsz, size_t used, int separate, const char *have) {
    // Read before anything is appended: `have` may be `out` itself, and the directories appended
    // here are all different, so none of them could make a later one count as present.
    const unsigned present = (have && have[0] != '\0') ? rootfs_lib_dirs_in_list(have) : 0;
    for (size_t i = 0; i < CORTEX_N_ROOTFS_LIB_DIRS; i++) {
        if (present & (1u << i)) continue;
        size_t dir_len = strlen(k_rootfs_lib_dirs[i]);
        if (separate) used = cortex_append(out, outsz, used, ":", 1);
        separate = 1;
        used = cortex_append(out, outsz, used, g_cortex_root, g_cortex_root_len);
        used = cortex_append(out, outsz, used, k_rootfs_lib_dirs[i], dir_len);
    }
    return used;
}

// All of them.
static size_t append_rootfs_lib_dirs(char *out, size_t outsz, size_t used, int separate) {
    return append_rootfs_lib_dirs_missing_from(out, outsz, used, separate, NULL);
}
