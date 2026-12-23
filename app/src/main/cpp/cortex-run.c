// libcortex-run.so: starts a program of a glibc rootfs, for apps that bring Cortex's runtime but manage
// a rootfs of their own (docs/embedding.md). It is an ordinary Android program under the name of a library,
// so that Android unpacks it to nativeLibraryDir, the one place an app may start programs from:
//
//     libcortex-run.so --rootfs DIR [OPTION...] [--] [PROGRAM [ARG...]]
//
// It does what the Cortex app and its bootstrap do for the app's own system (runtime/Environment.kt,
// cortex-pty.c, scripts/patch-bootstrap-ld.py): puts the hook into the rootfs, patches the calls that
// Android's seccomp filter kills out of its C library, makes its absolute links relative, sets the
// environment, and becomes the program, through libcortex-exec.so and the rootfs's ld.so.
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <elf.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <unistd.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function" // each architecture uses its own part
#include "hook/seccomp_patch.h"
#pragma GCC diagnostic pop

#ifndef CORTEX_VERSION
#define CORTEX_VERSION "unversioned"
#endif

#if defined(__aarch64__)
#define LDSO_NAME "ld-linux-aarch64.so.1"
#define TRIPLET "aarch64-linux-gnu"
#define MACHINE EM_AARCH64
#elif defined(__arm__)
#define LDSO_NAME "ld-linux-armhf.so.3"
#define TRIPLET "arm-linux-gnueabihf"
#define MACHINE EM_ARM
#else
#error "Cortex runs on 32-bit and 64-bit ARM"
#endif

static const char k_usage[] =
    "usage: libcortex-run.so --rootfs DIR [OPTION...] [--] [PROGRAM [ARG...]]\n"
    "\n"
    "Runs PROGRAM of the Linux system in DIR (default: the login shell of the user).\n"
    "\n"
    "  -r, --rootfs DIR       the root directory of a glibc system for this architecture\n"
    "  -w, --cwd DIR          start in DIR, a path of the rootfs (default: the user's home)\n"
    "  -u, --user UID[:GID[,GROUP...]]\n"
    "                         the user the programs see (default: 0:0, root)\n"
    "  -e, --env NAME=VALUE   set a variable; may be repeated\n"
    "      --exec FILE        libcortex-exec.so (default: next to this program)\n"
    "      --hook FILE        libcortex-hook.so (default: next to this program)\n"
    "      --prepare          only make the rootfs ready, all of it again, and run nothing\n"
    "      --version, --help\n";

static void fail(int code, const char *format, ...) __attribute__((noreturn, format(printf, 2, 3)));
static void fail(int code, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    fputs("cortex-run: ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(code);
}

static char *format_string(const char *format, ...) __attribute__((format(printf, 1, 2)));
static char *format_string(const char *format, ...) {
    char *s = NULL;
    va_list ap;
    va_start(ap, format);
    int n = vasprintf(&s, format, ap);
    va_end(ap);
    if (n < 0) fail(125, "out of memory");
    return s;
}

// ---- Paths of the rootfs --------------------------------------------------------------------

static char g_root[PATH_MAX]; // absolute, without a '/' at the end

// The real path of `path` of the rootfs, its links followed as they are inside it: a link to
// "/etc/alternatives/x" is a file of the rootfs, not of Android. 0, or -1 when it does not exist.
static int rootfs_path(const char *path, char out[PATH_MAX]) {
    char rest[PATH_MAX], done[PATH_MAX] = "", next[PATH_MAX], real[PATH_MAX], link[PATH_MAX];
    if (snprintf(rest, sizeof(rest), "%s", path) >= (int)sizeof(rest)) return -1;
    int links = 0;
    for (;;) {
        char *p = rest + strspn(rest, "/");
        size_t len = strcspn(p, "/");
        if (len == 0) break;
        char name[NAME_MAX + 1];
        if (len > NAME_MAX) return -1;
        memcpy(name, p, len);
        name[len] = '\0';
        memmove(rest, p + len, strlen(p + len) + 1);
        if (strcmp(name, ".") == 0) continue;
        if (strcmp(name, "..") == 0) {
            char *slash = strrchr(done, '/');
            if (slash) *slash = '\0';
            continue;
        }
        if (snprintf(next, sizeof(next), "%s/%s", done, name) >= (int)sizeof(next)) return -1;
        if (snprintf(real, sizeof(real), "%s%s", g_root, next) >= (int)sizeof(real)) return -1;
        ssize_t n = readlink(real, link, sizeof(link) - 1);
        if (n < 0) {
            if (errno != EINVAL) return -1;
            strcpy(done, next);
            continue;
        }
        link[n] = '\0';
        if (++links > 40) return -1;
        if (link[0] == '/') done[0] = '\0';
        if (snprintf(next, sizeof(next), "%s/%s", link, rest) >= (int)sizeof(next)) return -1;
        strcpy(rest, next);
    }
    if (snprintf(out, PATH_MAX, "%s%s", g_root, done) >= PATH_MAX) return -1;
    return 0;
}

static int rootfs_file(const char *path, char out[PATH_MAX]) {
    struct stat st;
    return rootfs_path(path, out) == 0 && stat(out, &st) == 0 && S_ISREG(st.st_mode) ? 0 : -1;
}

// ---- Files ------------------------------------------------------------------------------------

static unsigned char *read_file(const char *path, size_t *size, struct stat *st) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    unsigned char *data = NULL;
    if (fstat(fd, st) == 0 && S_ISREG(st->st_mode) && st->st_size > 0 && (data = malloc((size_t)st->st_size))) {
        size_t got = 0;
        ssize_t n;
        while (got < (size_t)st->st_size && (n = read(fd, data + got, (size_t)st->st_size - got)) > 0) got += (size_t)n;
        if (got != (size_t)st->st_size) {
            free(data);
            data = NULL;
        }
        *size = got;
    }
    close(fd);
    return data;
}

// Replaces `path` in one step: programs that are running keep the file they have mapped
static int replace_file(const char *path, const unsigned char *data, size_t size, mode_t mode, const struct timespec *mtime) {
    char *tmp = format_string("%s.cortex-%d", path, (int)getpid());
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    int ok = fd >= 0;
    for (size_t done = 0; ok && done < size;) {
        ssize_t n = write(fd, data + done, size - done);
        if (n <= 0) ok = 0;
        else done += (size_t)n;
    }
    if (ok && mtime) {
        const struct timespec times[2] = { { .tv_nsec = UTIME_OMIT }, *mtime };
        futimens(fd, times);
    }
    ok = ok && fchmod(fd, mode) == 0;
    int err = errno;
    if (fd >= 0 && close(fd) != 0 && ok) {
        ok = 0;
        err = errno;
    }
    if (ok && rename(tmp, path) != 0) {
        ok = 0;
        err = errno;
    }
    if (!ok) unlink(tmp);
    free(tmp);
    errno = err;
    return ok ? 0 : -1;
}

// ---- The rootfs, made ready ----------------------------------------------------------------------

// The programs of the rootfs find the hook at one place, whatever directory the app was installed to:
// the one they are started with has to be there, and to be this version of it
static void install_hook(const char *hook) {
    char dir[PATH_MAX];
    size_t size = 0, old_size = 0;
    struct stat st, old_st;
    unsigned char *data = read_file(hook, &size, &st);
    if (!data) fail(125, "cannot read the hook library %s: %s", hook, strerror(errno));
    if (rootfs_path("/usr/lib", dir) != 0) fail(125, "%s has no /usr/lib: is it the root of a Linux system?", g_root);
    char *target = format_string("%s/libcortex-hook.so", dir);
    unsigned char *old = lstat(target, &old_st) == 0 && S_ISREG(old_st.st_mode) ? read_file(target, &old_size, &old_st) : NULL;
    if (!old || old_size != size || memcmp(old, data, size) != 0) {
        if (replace_file(target, data, size, 0755, NULL) != 0) fail(125, "cannot write %s: %s", target, strerror(errno));
    }
    free(old);
    free(data);
    free(target);
}

#if defined(__aarch64__)
// The three calls glibc makes on its own (scripts/patch-bootstrap-ld.py): set_robust_list and rseq when
// a program starts, before any library could take them, and clone3 for threads and new processes, with
// all signals blocked, where the hook's SIGSYS handler cannot run
static size_t patch_glibc_calls(unsigned char *data, size_t start, size_t end) {
    size_t patched = 0;
    for (size_t pos = (start + 3) & ~(size_t)3; pos + 4 <= end; pos += 4) {
        uint32_t insn = rd32(data + pos);
        if ((insn & 0x7fe0001fu) != 0x52800008u) continue; // mov x8, #nr
        uint32_t nr = (insn >> 5) & 0xffff;
        if (nr != 99 && nr != 293 && nr != 435) continue;
        for (size_t s = pos + 4, i = 0; s + 4 <= end && i < CORTEX_STATIC_WINDOW; s += 4, i++) {
            uint32_t next = rd32(data + s);
            if (next == 0xd4000001u) {
                wr32(data + s, nr == 99 ? 0xd503201fu /* nop */ : 0x928004a0u /* mov x0, #-38 */);
                patched++;
                break;
            }
            if (a64_ends_syscall_window(next)) break;
        }
    }
    return patched;
}
#else
static size_t patch_glibc_calls(unsigned char *data, size_t start, size_t end) {
    return arm_patch_seccomp_syscalls(data, start, end);
}
#endif

#if defined(__LP64__)
typedef Elf64_Ehdr Ehdr;
typedef Elf64_Phdr Phdr;
#define ELF_CLASS ELFCLASS64
#else
typedef Elf32_Ehdr Ehdr;
typedef Elf32_Phdr Phdr;
#define ELF_CLASS ELFCLASS32
#endif

// Whether the file starts like an ELF program of this architecture
static int is_our_elf(const unsigned char *data, size_t size) {
    const Ehdr *eh = (const Ehdr *)data;
    return size >= sizeof(Ehdr) && memcmp(data, ELFMAG, SELFMAG) == 0 && data[EI_CLASS] == ELF_CLASS &&
           eh->e_machine == MACHINE && eh->e_phentsize == sizeof(Phdr) && eh->e_phoff <= size &&
           eh->e_phnum <= (size - eh->e_phoff) / sizeof(Phdr);
}

#define CLIB_XATTR "user.cortex.clib"

// Patches one library of the rootfs, unless it is known to be done: that is recorded with its size and time,
// so that a library an update brought is looked at again
static void patch_library(const char *path) {
    char real[PATH_MAX], marker[96], seen[96];
    struct stat st;
    if (rootfs_file(path, real) != 0 || stat(real, &st) != 0) return;
#define MARKER() snprintf(marker, sizeof(marker), "1 %lld %lld.%09ld", (long long)st.st_size, (long long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec)
    MARKER();
    ssize_t n = getxattr(real, CLIB_XATTR, seen, sizeof(seen) - 1);
    if (n > 0) {
        seen[n] = '\0';
        if (strcmp(seen, marker) == 0) return;
    }
    size_t size = 0;
    unsigned char *data = read_file(real, &size, &st);
    if (!data) fail(125, "cannot read %s: %s", real, strerror(errno));
    size_t patched = 0;
    if (is_our_elf(data, size)) {
        const Ehdr *eh = (const Ehdr *)data;
        const Phdr *ph = (const Phdr *)(data + eh->e_phoff);
        for (int i = 0; i < eh->e_phnum; i++) {
            if (ph[i].p_type != PT_LOAD || !(ph[i].p_flags & PF_X)) continue;
            if (ph[i].p_offset > size || ph[i].p_filesz > size - ph[i].p_offset) continue;
            patched += patch_glibc_calls(data, ph[i].p_offset, ph[i].p_offset + ph[i].p_filesz);
        }
    }
    if (patched > 0 && replace_file(real, data, size, st.st_mode & 07777, &st.st_mtim) != 0)
        fail(125, "cannot write %s: %s", real, strerror(errno));
    free(data);
    if (stat(real, &st) == 0) {
        MARKER();
        setxattr(real, CLIB_XATTR, marker, strlen(marker), 0); // without it, it is looked at each time
    }
#undef MARKER
}

// A link to "/etc/alternatives/awk", as distributions have by the hundred, is one to a file of Android when
// the kernel follows it. The links that programs of the rootfs make are right (the hook sees to it), but not
// those it was unpacked with: they are made relative, once. Links to what is Android's stay.
#define LINKS_MARK "/var/lib/cortex/links-relative"

static int relative_link(const char *path, const struct stat *st, int type, struct FTW *at) {
    (void)st;
    static const char *const dirs[] = { "bin", "boot", "etc", "home", "lib", "lib32", "lib64", "media", "mnt", "opt",
                                        "root", "run", "sbin", "srv", "tmp", "usr", "var" };
    char target[PATH_MAX], next[PATH_MAX];
    if (type != FTW_SL && type != FTW_SLN) return 0;
    ssize_t n = readlink(path, target, sizeof(target) - 1);
    if (n < 2 || target[0] != '/') return 0;
    target[n] = '\0';
    size_t root_len = strlen(g_root), first = strcspn(target + 1, "/");
    if (strncmp(target, g_root, root_len) == 0 && (target[root_len] == '/' || target[root_len] == '\0')) return 0;
    int ours = 0;
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]) && !ours; i++)
        ours = strlen(dirs[i]) == first && strncmp(target + 1, dirs[i], first) == 0;
    if (!ours) return 0;
    size_t used = 0;
    for (int i = 1; i < at->level && used + 3 < sizeof(next); i++) {
        memcpy(next + used, "../", 3);
        used += 3;
    }
    if (snprintf(next + used, sizeof(next) - used, "%s", target + 1) >= (int)(sizeof(next) - used)) return 0;
    char *tmp = format_string("%s.cortex-%d", path, (int)getpid());
    unlink(tmp);
    if (symlink(next, tmp) != 0 || rename(tmp, path) != 0) unlink(tmp); // a directory that cannot be written
    free(tmp);
    return 0;
}

static void make_links_relative(int again) {
    char dir[PATH_MAX];
    char *mark = format_string("%s" LINKS_MARK, g_root);
    if (again || access(mark, F_OK) != 0) {
        nftw(g_root, relative_link, 32, FTW_PHYS | FTW_MOUNT);
        if (rootfs_path("/var/lib", dir) == 0) {
            char *own = format_string("%s/cortex", dir), *file = format_string("%s/links-relative", own);
            mkdir(own, 0755);
            int fd = open(file, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
            if (fd >= 0) close(fd);
            free(own);
            free(file);
        }
    }
    free(mark);
}

static const char *const k_ldso_paths[] = { "/lib/" LDSO_NAME, "/lib/" TRIPLET "/" LDSO_NAME, "/usr/lib/" LDSO_NAME, "/usr/lib/" TRIPLET "/" LDSO_NAME };

static void prepare_rootfs(const char *hook, char ldso[PATH_MAX], int again) {
    int found = 0;
    for (size_t i = 0; i < sizeof(k_ldso_paths) / sizeof(k_ldso_paths[0]) && !found; i++)
        found = rootfs_file(k_ldso_paths[i], ldso) == 0;
    if (!found) fail(125, "no %s in %s: it has to be a glibc system for this architecture", LDSO_NAME, g_root);
    make_links_relative(again);
    if (access(ldso, X_OK) != 0) chmod(ldso, 0755);
    patch_library(ldso + strlen(g_root));
    static const char *const libs[] = { "/lib/" TRIPLET "/libc.so.6", "/usr/lib/" TRIPLET "/libc.so.6", "/lib/libc.so.6", "/usr/lib/libc.so.6" };
    for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]); i++) patch_library(libs[i]);
    install_hook(hook);
}

// ---- The user ----------------------------------------------------------------------------------

struct rootfs_user {
    unsigned long uid, gid;
    char groups[512]; // "4,27", or empty
    char name[64], home[PATH_MAX], shell[PATH_MAX];
};

static void parse_user(const char *arg, struct rootfs_user *u) {
    char *end;
    const char *p = arg;
    if (!isdigit((unsigned char)*p)) goto wrong;
    u->uid = u->gid = strtoul(p, &end, 10);
    if (*end == ':') {
        p = end + 1;
        if (!isdigit((unsigned char)*p)) goto wrong;
        u->gid = strtoul(p, &end, 10);
        if (*end == ',') {
            if (end[1] == '\0' || strspn(end + 1, "0123456789,") != strlen(end + 1) || strlen(end + 1) >= sizeof(u->groups)) goto wrong;
            strcpy(u->groups, end + 1);
            end += strlen(end);
        }
    }
    if (*end == '\0' && u->uid < 0xffffffffUL && u->gid < 0xffffffffUL) return;
wrong:
    fail(125, "--user %s: expected UID[:GID[,GROUP...]]", arg);
}

// The user's name, home and shell from the rootfs's /etc/passwd
static void find_user(struct rootfs_user *u) {
    char path[PATH_MAX], line[4096];
    snprintf(u->name, sizeof(u->name), "%s", u->uid == 0 ? "root" : "user");
    strcpy(u->home, u->uid == 0 ? "/root" : "/");
    FILE *f = rootfs_file("/etc/passwd", path) == 0 ? fopen(path, "re") : NULL;
    while (f && fgets(line, sizeof(line), f)) {
        // name:password:uid:gid:comment:home:shell
        char *field[7], *p = line;
        int n = 0;
        line[strcspn(line, "\n")] = '\0';
        while (n < 7 && p) field[n++] = strsep(&p, ":");
        if (n < 7 || !isdigit((unsigned char)*field[2]) || strtoul(field[2], NULL, 10) != u->uid) continue;
        snprintf(u->name, sizeof(u->name), "%s", field[0]);
        if (field[5][0] == '/') snprintf(u->home, sizeof(u->home), "%s", field[5]);
        if (field[6][0] == '/') snprintf(u->shell, sizeof(u->shell), "%s", field[6]);
        break;
    }
    if (f) fclose(f);
    if (u->shell[0] == '\0' || rootfs_file(u->shell, path) != 0)
        strcpy(u->shell, rootfs_file("/bin/bash", path) == 0 ? "/bin/bash" : "/bin/sh");
}

// ---- The environment --------------------------------------------------------------------------------

static char **g_env;
static size_t g_env_count;

static size_t name_length(const char *entry) { return strcspn(entry, "="); }

static char **find_env(const char *entry) {
    size_t len = name_length(entry);
    for (size_t i = 0; i < g_env_count; i++)
        if (name_length(g_env[i]) == len && strncmp(g_env[i], entry, len) == 0) return &g_env[i];
    return NULL;
}

static void put_env(char *entry) {
    char **old = find_env(entry);
    if (old) {
        *old = entry;
        return;
    }
    g_env = realloc(g_env, (g_env_count + 2) * sizeof(*g_env));
    if (!g_env) fail(125, "out of memory");
    g_env[g_env_count++] = entry;
    g_env[g_env_count] = NULL;
}

static void put_env_default(char *entry) {
    if (!find_env(entry)) put_env(entry);
}

// Variables of the app's process that mean something else, or nothing, in the rootfs
static int is_androids(const char *entry) {
    static const char *const names[] = { "PATH", "HOME", "TMPDIR", "SHELL", "USER", "LOGNAME", "PWD", "OLDPWD", "BOOTCLASSPATH",
                                         "DEX2OATBOOTCLASSPATH", "SYSTEMSERVERCLASSPATH", "STANDALONE_SYSTEMSERVER_JARS", "CLASSPATH" };
    size_t len = name_length(entry);
    if (strncmp(entry, "LD_", 3) == 0 || strncmp(entry, "CORTEX_", 7) == 0) return 1;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (strlen(names[i]) == len && strncmp(entry, names[i], len) == 0) return 1;
    return 0;
}

// As LibraryPath.kt (scripts/check-library-path.py compares them)
static const char *const k_rootfs_lib_dirs[] = {
    "/lib/aarch64-linux-gnu", "/usr/lib/aarch64-linux-gnu",
    "/lib/arm-linux-gnueabihf", "/usr/lib/arm-linux-gnueabihf",
    "/lib", "/usr/lib", "/usr/local/lib",
    "/usr/lib/systemd", "/lib/systemd",
    "/usr/lib/aarch64-linux-gnu/systemd", "/lib/aarch64-linux-gnu/systemd",
    "/usr/lib/arm-linux-gnueabihf/systemd", "/lib/arm-linux-gnueabihf/systemd",
};

static char *rootfs_list(const char *name, const char *const *dirs, size_t n, const char *tail) {
    char *list = format_string("%s=", name);
    for (size_t i = 0; i < n; i++) {
        char *longer = format_string("%s%s%s%s", list, i ? ":" : "", g_root, dirs[i]);
        free(list);
        list = longer;
    }
    char *all = format_string("%s%s", list, tail);
    free(list);
    return all;
}

static void make_environment(const struct rootfs_user *u, const char *runner) {
    static const char *const bins[] = { "/usr/local/sbin", "/usr/local/bin", "/usr/sbin", "/usr/bin", "/sbin", "/bin" };
    put_env(format_string("CORTEX_ROOT=%s", g_root));
    put_env(format_string("CORTEX_EXEC_RUNNER=%s", runner));
    put_env(format_string("CORTEX_IDS=%lu,%lu,%lu:%lu,%lu,%lu%s%s", u->uid, u->uid, u->uid, u->gid, u->gid, u->gid,
                          u->groups[0] ? ":" : "", u->groups));
    put_env(format_string("LD_PRELOAD=%s/usr/lib/libcortex-hook.so", g_root));
    put_env(rootfs_list("LD_LIBRARY_PATH", k_rootfs_lib_dirs, sizeof(k_rootfs_lib_dirs) / sizeof(k_rootfs_lib_dirs[0]), ""));
    put_env(rootfs_list("PATH", bins, sizeof(bins) / sizeof(bins[0]), ":/system/bin:/system/xbin"));
    put_env(format_string("GLIBC_TUNABLES=glibc.pthread.rseq=0"));
    put_env(format_string("HOME=%s%s", g_root, strcmp(u->home, "/") == 0 ? "" : u->home));
    put_env(format_string("TMPDIR=%s/tmp", g_root));
    put_env(format_string("USER=%s", u->name));
    put_env(format_string("LOGNAME=%s", u->name));
    put_env(format_string("SHELL=%s", u->shell));
    put_env(format_string("LOCPATH=%s/usr/lib/locale", g_root));
    put_env(format_string("TERMINFO_DIRS=%s/etc/terminfo:%s/lib/terminfo:%s/usr/share/terminfo:/usr/share/terminfo", g_root, g_root, g_root));
    put_env(format_string("GCONV_PATH=%s/usr/lib/%s/gconv", g_root, TRIPLET));
    put_env_default(format_string("TERM=xterm-256color"));
    put_env_default(format_string("LANG=C.UTF-8"));
}

// ---- The start ------------------------------------------------------------------------------------------

// The file `path` names is a program that the dynamic linker of the rootfs starts
static int is_dynamic_program(const char *real) {
    unsigned char head[4096];
    int fd = open(real, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, head, sizeof(head)) : -1;
    if (fd >= 0) close(fd);
    if (n <= 0 || !is_our_elf(head, (size_t)n)) return 0;
    const Ehdr *eh = (const Ehdr *)head;
    const Phdr *ph = (const Phdr *)(head + eh->e_phoff);
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_INTERP || ph[i].p_offset >= (size_t)n || ph[i].p_filesz > (size_t)n - ph[i].p_offset) continue;
        const char *interp = (const char *)head + ph[i].p_offset;
        return memmem(interp, ph[i].p_filesz, "/" LDSO_NAME, sizeof("/" LDSO_NAME)) != NULL;
    }
    return 0;
}

// What an app has changed for itself, and exec would pass on: ignored and blocked signals, the
// mask of new files (Android's is 077)
static void reset_process(void) {
    for (int sig = 1; sig < 32; sig++)
        if (sig != SIGKILL && sig != SIGSTOP) signal(sig, SIG_DFL);
    uint64_t none = 0;
    syscall(SYS_rt_sigprocmask, SIG_SETMASK, &none, NULL, 8);
    umask(022);
}

static const char *next_to_us(const char *name) {
    static char self[PATH_MAX];
    if (!self[0]) {
        ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
        if (n <= 0) fail(125, "cannot read /proc/self/exe: %s", strerror(errno));
        self[n] = '\0';
        *strrchr(self, '/') = '\0';
    }
    return format_string("%s/%s", self, name);
}

// The value of an option: "--name VALUE", "--name=VALUE", "-n VALUE" or "-nVALUE"; NULL: not this option
static const char *option(char **argv, int *i, const char *name, char letter) {
    const char *a = argv[*i];
    size_t len = strlen(name);
    if (strncmp(a, name, len) == 0 && a[len] == '=') return a + len + 1;
    if (letter && a[0] == '-' && a[1] == letter && a[2]) return a + 2;
    if (strcmp(a, name) != 0 && !(letter && a[0] == '-' && a[1] == letter)) return NULL;
    if (!argv[*i + 1]) fail(125, "%s needs a value (see --help)", a);
    return argv[++*i];
}

int main(int argc, char **argv) {
    const char *root = NULL, *cwd = NULL, *hook = NULL, *runner = NULL, *v;
    struct rootfs_user user;
    memset(&user, 0, sizeof(user));
    int prepare_only = 0, i = 1, n_vars = 0;
    char **vars = calloc((size_t)argc + 1, sizeof(*vars));
    if (!vars) fail(125, "out of memory");
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        if (strcmp(argv[i], "--help") == 0) return fputs(k_usage, stdout) < 0;
        if (strcmp(argv[i], "--version") == 0) return puts("cortex-run " CORTEX_VERSION) < 0;
        if (strcmp(argv[i], "--prepare") == 0) prepare_only = 1;
        else if ((v = option(argv, &i, "--rootfs", 'r'))) root = v;
        else if ((v = option(argv, &i, "--cwd", 'w'))) cwd = v;
        else if ((v = option(argv, &i, "--user", 'u'))) parse_user(v, &user);
        else if ((v = option(argv, &i, "--exec", 0))) runner = v;
        else if ((v = option(argv, &i, "--hook", 0))) hook = v;
        else if ((v = option(argv, &i, "--env", 'e'))) {
            if (!strchr(v, '=') || v[0] == '=') fail(125, "--env %s: expected NAME=VALUE", v);
            vars[n_vars++] = (char *)v;
        } else fail(125, "unknown option %s (see --help)", argv[i]);
    }

    if (!root) fail(125, "no --rootfs (see --help)");
    // As the app spells it: a path under /data/user/0 is told to programs that way, not as the
    // /data/data it may be a link to
    if (root[0] == '/') snprintf(g_root, sizeof(g_root), "%s", root);
    else if (!realpath(root, g_root)) fail(125, "%s: %s", root, strerror(errno));
    size_t len = strlen(g_root);
    while (len > 0 && g_root[len - 1] == '/') g_root[--len] = '\0';
    struct stat st;
    if (len == 0) fail(125, "--rootfs /: that is Android's own system");
    if (stat(g_root, &st) != 0 || !S_ISDIR(st.st_mode)) fail(125, "%s is not a directory", g_root);
    if (!runner) runner = next_to_us("libcortex-exec.so");
    if (!hook) hook = next_to_us("libcortex-hook.so");
    if (runner[0] != '/') fail(125, "--exec %s: not an absolute path", runner);
    if (access(runner, X_OK) != 0)
        fail(125, "cannot run %s: %s (android:extractNativeLibs has to be true)", runner, strerror(errno));

    umask(022);
    char ldso[PATH_MAX];
    prepare_rootfs(hook, ldso, prepare_only);
    if (prepare_only) return 0;

    find_user(&user);
    extern char **environ;
    for (char **e = environ; e && *e; e++)
        if (strchr(*e, '=') && !is_androids(*e)) put_env(*e);
    make_environment(&user, runner);
    for (int k = 0; k < n_vars; k++) put_env(vars[k]);

    char dir[PATH_MAX];
    if (rootfs_path(cwd ? cwd : user.home, dir) != 0 || chdir(dir) != 0) {
        if (cwd) fail(125, "--cwd %s: %s", cwd, strerror(errno ? errno : ENOENT));
        if (chdir(g_root) != 0) fail(125, "%s: %s", g_root, strerror(errno));
    }

    // <ld.so> --argv0 <name> <program> <args>..., as the app starts its shell. What is not a dynamic
    // program with a path (a name to look up in PATH, a script, a static program) is left to the
    // rootfs's shell, whose exec goes through the hook, which knows how to start all of them.
    char **program = argv + i;
    int n_args = argc - i;
    char *login[] = { user.shell, (char *)"-l", NULL };
    if (n_args == 0) {
        program = login;
        n_args = 2;
    }
    char **args = calloc((size_t)n_args + 8, sizeof(*args));
    if (!args) fail(125, "out of memory");
    char real[PATH_MAX];
    int n = 0;
    args[n++] = ldso;
    args[n++] = (char *)"--argv0";
    // The path to the program itself, its links not followed: a program that goes by its name (busybox)
    // or looks for files next to it finds what it expects
    if (program[0][0] == '/' && rootfs_file(program[0], real) == 0 && is_dynamic_program(real)) {
        if (access(real, X_OK) != 0) fail(126, "%s: %s", program[0], strerror(errno));
        args[n++] = program[0];
        char *slash = strrchr(program[0], '/');
        char parent[PATH_MAX], *name = slash + 1;
        *slash = '\0';
        int ok = rootfs_path(program[0], parent) == 0;
        *slash = '/';
        char *in_place = ok ? format_string("%s/%s", parent, name) : NULL;
        // (unless the link is one that only the rootfs can follow)
        args[n++] = in_place && access(in_place, X_OK) == 0 ? in_place : real;
        for (int k = 1; k < n_args; k++) args[n++] = program[k];
    } else {
        if (rootfs_file("/bin/sh", real) != 0 || !is_dynamic_program(real)) fail(126, "%s has no /bin/sh to start %s with", g_root, program[0]);
        args[n++] = (char *)"sh";
        args[n++] = real;
        args[n++] = (char *)"-c";
        args[n++] = (char *)"exec \"$0\" \"$@\"";
        for (int k = 0; k < n_args; k++) args[n++] = program[k];
    }
    reset_process();
    execve(runner, args, g_env);
    fail(126, "cannot run %s: %s", runner, strerror(errno));
}
