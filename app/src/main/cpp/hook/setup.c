// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Start-up (CORTEX_ROOT, certificate and time zone defaults), /proc/self/exe, rewrite_path() and
// the short names of Unix sockets.

static char g_exec_runner[PATH_MAX] = {0};

#ifndef CORTEX_HOST_TEST

static char g_real_exe[PATH_MAX] = {0};
static int g_initialized = 0;

#ifndef CORTEX_HOST_TEST
// The locks that make the hardlink and owner tables are held across fork(): a child forked while
// another thread of the parent was making one found it locked for good, and its next ln or chown
// waited forever (the thread that would have let it go is not in the child)
static void cortex_tables_prefork(void) {
    pthread_mutex_lock(&g_hardlinks_lock);
    pthread_mutex_lock(&g_ow_lock);
}

static void cortex_tables_postfork(void) {
    pthread_mutex_unlock(&g_ow_lock);
    pthread_mutex_unlock(&g_hardlinks_lock);
}

static void cortex_postfork_child(void) {
    ids_after_fork();
    cortex_tables_postfork();
}

static void cortex_register_atfork(void) {
    pthread_atfork(cortex_tables_prefork, cortex_tables_postfork, cortex_postfork_child);
}
#endif

static void init_cortex_hook(void) {
    if (g_initialized) return;
#ifndef CORTEX_HOST_TEST
    cortex_libc_syscall(SYS_getpid, 0); // looks up the C library's syscall() now, before any fork
    static pthread_once_t atfork_once = PTHREAD_ONCE_INIT;
    pthread_once(&atfork_once, cortex_register_atfork);
#endif
    const char *root = cortex_libc_getenv("CORTEX_ROOT");
    if (root && strlen(root) > 0) {
        size_t len = strlen(root);
        if (len > sizeof(g_cortex_root) - 1) len = sizeof(g_cortex_root) - 1;
        if (root[len - 1] == '/') len--;
        cortex_set_root(root, len);
    } else {
        Dl_info info;
        if (dladdr((void *)init_cortex_hook, &info) && info.dli_fname) {
            const char *p = strstr(info.dli_fname, "/usr/lib/libcortex-hook");
            if (p && p > info.dli_fname) {
                size_t len = p - info.dli_fname;
                if (len < sizeof(g_cortex_root)) {
                    cortex_set_root(info.dli_fname, len);
                }
            }
        }
    }
    const char *curr_real_exe = cortex_libc_getenv("CORTEX_REAL_EXE");
    if (curr_real_exe && curr_real_exe[0] != '\0') {
        cortex_copy_cstr(g_real_exe, sizeof(g_real_exe), curr_real_exe);
    }
    const char *curr_exec_runner = cortex_libc_getenv("CORTEX_EXEC_RUNNER");
    if (curr_exec_runner && curr_exec_runner[0] != '\0') {
        cortex_copy_cstr(g_exec_runner, sizeof(g_exec_runner), curr_exec_runner);
    }
    if (g_cortex_root[0] != '\0') {
        const char *curr_tzdir = cortex_libc_getenv("TZDIR");
        if (!curr_tzdir || curr_tzdir[0] == '\0') {
            char tzdir_buf[PATH_MAX];
            snprintf(tzdir_buf, sizeof(tzdir_buf), "%s/usr/share/zoneinfo", g_cortex_root);
            cortex_libc_setenv("TZDIR", tzdir_buf, 0);
        }

        const char *curr_cert = cortex_libc_getenv("SSL_CERT_FILE");
        if (!curr_cert || curr_cert[0] == '\0' || strcmp(curr_cert, "/etc/ssl/certs/ca-certificates.crt") == 0) {
            char cert_buf[PATH_MAX];
            snprintf(cert_buf, sizeof(cert_buf), "%s/etc/ssl/certs/ca-certificates.crt", g_cortex_root);
            cortex_libc_setenv("SSL_CERT_FILE", cert_buf, 1);
        }

        const char *curr_cert_dir = cortex_libc_getenv("SSL_CERT_DIR");
        if (!curr_cert_dir || curr_cert_dir[0] == '\0' || strcmp(curr_cert_dir, "/etc/ssl/certs") == 0) {
            char cert_dir_buf[PATH_MAX];
            snprintf(cert_dir_buf, sizeof(cert_dir_buf), "%s/etc/ssl/certs:/system/etc/security/cacerts", g_cortex_root);
            cortex_libc_setenv("SSL_CERT_DIR", cert_dir_buf, 1);
        }

        const char *curr_curl = cortex_libc_getenv("CURL_CA_BUNDLE");
        if (!curr_curl || curr_curl[0] == '\0' || strcmp(curr_curl, "/etc/ssl/certs/ca-certificates.crt") == 0) {
            char curl_buf[PATH_MAX];
            snprintf(curl_buf, sizeof(curl_buf), "%s/etc/ssl/certs/ca-certificates.crt", g_cortex_root);
            cortex_libc_setenv("CURL_CA_BUNDLE", curl_buf, 1);
        }

        // glibc loads its character set converters (gconv: ISO-8859-1, CP1254, UTF-16, ...) from
        // /usr/lib/<arch>/gconv with its own internal open() and dlopen(), which no hook sees: there
        // is no such directory on Android, and every conversion but UTF-8's failed (iconv
        // "conversion from `ISO-8859-1' is not supported", GTK "Error converting selection from
        // STRING", vim and git with Latin-1 files). GCONV_PATH names the rootfs's, of this process's
        // architecture: one inherited from a program of the other (armhf from arm64) is replaced, a
        // directory of the user's own is kept.
#if defined(__aarch64__)
        static const char gconv_rel[] = "/usr/lib/aarch64-linux-gnu/gconv";
#elif defined(__arm__)
        static const char gconv_rel[] = "/usr/lib/arm-linux-gnueabihf/gconv";
#elif defined(__x86_64__)
        static const char gconv_rel[] = "/usr/lib/x86_64-linux-gnu/gconv";
#else
        static const char gconv_rel[] = "";
#endif
        if (gconv_rel[0] != '\0') {
            char gconv_buf[PATH_MAX];
            snprintf(gconv_buf, sizeof(gconv_buf), "%s%s", g_cortex_root, gconv_rel);
            const char *curr_gconv = cortex_libc_getenv("GCONV_PATH");
            int set = !curr_gconv || curr_gconv[0] == '\0';
            if (!set && strcmp(curr_gconv, gconv_buf) != 0) {
                // ours, for another architecture: "<root>/usr/lib/<triplet>/gconv"
                size_t rl = strlen(g_cortex_root), cl = strlen(curr_gconv);
                set = strncmp(curr_gconv, g_cortex_root, rl) == 0 && strncmp(curr_gconv + rl, "/usr/lib/", 9) == 0 &&
                      cl > rl + 9 + 6 && strcmp(curr_gconv + cl - 6, "/gconv") == 0 &&
                      memchr(curr_gconv + rl + 9, '/', cl - rl - 9 - 6) == NULL && strchr(curr_gconv, ':') == NULL;
            }
            if (set) cortex_libc_setenv("GCONV_PATH", gconv_buf, 1);
        }

        const char *curr_godebug = cortex_libc_getenv("GODEBUG");
        if (!curr_godebug || curr_godebug[0] == '\0') {
            cortex_libc_setenv("GODEBUG", "netdns=cgo", 0);
        } else if (strstr(curr_godebug, "netdns") == NULL) {
            char godebug_buf[512];
            snprintf(godebug_buf, sizeof(godebug_buf), "%s,netdns=cgo", curr_godebug);
            cortex_libc_setenv("GODEBUG", godebug_buf, 1);
        }
    }
    g_initialized = 1;
}

// Before the program runs: init_cortex_hook() sets variables, and setenv() may move the block the
// environment is kept in. A program that had changed its environment (putenv, setenv) and passed it
// to execv() before its first call into the hook handed the exec code a block that was freed by the
// time it was read.
__attribute__((constructor(103))) static void init_cortex_hook_early(void) {
    // The ids this program was started with, before anything can clear or shadow the environment.
    ids_load();
    init_cortex_hook();
}

// The kernel names a process for the file it started: for a program that ld.so starts (all of
// Ubuntu's dynamic programs in Cortex) that is the loader's, "ld-linux-aarch6" for each of them, and
// pidof, pgrep -x, pkill NAME, killall and `ps -o comm` found nothing by the program's name (#115).
// The program is named for the name it was started as, as the kernel would have (a login shell's
// "-bash" is "bash"). It is left alone when the process has a name of its own already.
__attribute__((constructor(105))) static void cortex_name_process(void) {
    char cur[16] = {0};
    if (cortex_libc_syscall(SYS_prctl, 16 /* PR_GET_NAME */, cur) != 0) return;
    if (strncmp(cur, "ld-linux", 8) != 0 && strncmp(cur, "ld-2.", 5) != 0) return;
    const char *name = program_invocation_name;
    if (!name) return;
    while (*name == '-') name++;
    const char *slash = strrchr(name, '/');
    if (slash) name = slash + 1;
    if (name[0] == '\0' || strncmp(name, "ld-linux", 8) == 0 || strncmp(name, "ld-2.", 5) == 0) return;
    char comm[16];
    size_t n = 0;
    while (n < 15 && name[n]) {
        comm[n] = name[n];
        n++;
    }
    comm[n] = '\0';
    cortex_libc_syscall(SYS_prctl, 15 /* PR_SET_NAME */, comm);
}

void tzset(void) {
    static void (*orig_tzset)(void) = NULL;
    if (!orig_tzset) orig_tzset = (void (*)(void))dlsym(RTLD_NEXT, "tzset");
    init_cortex_hook();
    if (g_cortex_root[0] != '\0') {
        const char *curr_tzdir = cortex_libc_getenv("TZDIR");
        if (!curr_tzdir || curr_tzdir[0] == '\0') {
            char tzdir_buf[PATH_MAX];
            snprintf(tzdir_buf, sizeof(tzdir_buf), "%s/usr/share/zoneinfo", g_cortex_root);
            cortex_libc_setenv("TZDIR", tzdir_buf, 0);
        }
    }
    if (orig_tzset) orig_tzset();
}

static int is_proc_self_exe(const char *path) {
    if (!path) return 0;
    if (strcmp(path, "/proc/self/exe") == 0 ||
        strcmp(path, "/proc/thread-self/exe") == 0) {
        return 1;
    }
    if (strncmp(path, "/proc/", 6) == 0) {
        const char *p = path + 6;
        while (*p >= '0' && *p <= '9') p++;
        if (strcmp(p, "/exe") == 0) {
            pid_t pid = (pid_t)atoi(path + 6);
            if (pid == getpid()) {
                return 1;
            }
        }
    }
    return 0;
}

// Where the program is, from the command line the loader was given ("ld.so ... --argv0 NAME PROGRAM
// ..." names it after the name; started as "ld.so PROGRAM ..." it is the first word), for the
// programs that were not given it in CORTEX_REAL_EXE. Has to run before the command line is
// presented as the program's own (cortex_present_cmdline).
static int is_ldso_name(const char *path);
static int ldso_program_index(char *const argv[], int *has_library_path);
static void real_exe_from_cmdline(void) {
    if (g_real_exe[0] != '\0') return;
    int fd = open("/proc/self/cmdline", O_RDONLY);
    if (fd >= 0) {
        char cmdline[8192];
        ssize_t n = read(fd, cmdline, sizeof(cmdline) - 1);
        close(fd);
        if (n > 0) {
            cmdline[n] = '\0';
            char *args[64] = {0};
            int ac = 0;
            char *p = cmdline;
            while (p < cmdline + n && ac < 63) {
                args[ac++] = p;
                p += strlen(p) + 1;
            }
            // After the loader's options, whatever their order (the runner's name is there for the loader's)
            const char *base = ac > 0 ? strrchr(args[0], '/') : NULL;
            base = base ? base + 1 : (ac > 0 ? args[0] : "");
            int at = is_ldso_name(args[0] ? args[0] : "") || strcmp(base, "libcortex-exec.so") == 0 ||
                     (ac > 1 && (strcmp(args[1], "--argv0") == 0 || strcmp(args[1], "--preload") == 0 || strcmp(args[1], "--library-path") == 0))
                         ? ldso_program_index(args, NULL) : -1;
            if (at > 0) cortex_copy_cstr(g_real_exe, sizeof(g_real_exe), args[at]);
            if (g_real_exe[0] == '\0' && ac > 0 && args[0] && args[0][0] != '\0') {
                strncpy(g_real_exe, args[0], sizeof(g_real_exe) - 1);
                g_real_exe[sizeof(g_real_exe) - 1] = '\0';
            }
        }
    }
}

static ssize_t handle_proc_self_exe(char *buf, size_t bufsiz) {
    if (!buf || bufsiz == 0) {
        errno = EINVAL;
        return -1;
    }
    init_cortex_hook();
    real_exe_from_cmdline();

    if (g_real_exe[0] != '\0') {
        char stripped[PATH_MAX];
        const char *out_path = g_real_exe;
        if (g_cortex_root[0] != '\0') {
            size_t rlen = g_cortex_root_len;
            if (strncmp(g_real_exe, g_cortex_root, rlen) == 0 &&
                (g_real_exe[rlen] == '/' || g_real_exe[rlen] == '\0')) {
                out_path = g_real_exe + rlen;
                if (out_path[0] == '\0') out_path = "/";
            }
        }
        strncpy(stripped, out_path, sizeof(stripped) - 1);
        stripped[sizeof(stripped) - 1] = '\0';

        size_t len = strlen(stripped);
        size_t copy_len = (len < bufsiz) ? len : bufsiz;
        memcpy(buf, stripped, copy_len);
        return (ssize_t)copy_len;
    }
    return -1;
}

// Reads /proc/PID/<name> (NUL-separated entries) into buf; its length, or -1
static ssize_t read_proc_entries(int pid, const char *name, char *buf, size_t size) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/%s", pid, name);
    int fd = (int)cortex_libc_syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t have = 0;
    while (have < size - 1) {
        ssize_t k = cortex_libc_syscall(SYS_read, fd, buf + have, size - 1 - have);
        if (k <= 0) break;
        have += (size_t)k;
    }
    cortex_libc_syscall(SYS_close, fd);
    buf[have] = '\0';
    return (ssize_t)have;
}

static int is_ldso_name(const char *path) {
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    return strncmp(b, "ld-linux", 8) == 0 || strncmp(b, "ld-2.", 5) == 0;
}

// How many bytes /proc/self/cmdline holds: the argument area the kernel reports for this process.
// -1 when it cannot be read.
static ssize_t proc_self_cmdline_length(void) {
    int fd = (int)cortex_libc_syscall(SYS_openat, AT_FDCWD, "/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char chunk[8192];
    ssize_t total = 0;
    for (;;) {
        ssize_t k = (ssize_t)cortex_libc_syscall(SYS_read, fd, chunk, sizeof(chunk));
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            if (k < 0) total = -1;
            break;
        }
        total += k;
    }
    cortex_libc_syscall(SYS_close, fd);
    return total;
}

// ld.so's own entry in the list of loaded objects has the name ld.so was started by, which is the first
// string of the area that is about to be written over: it said "sleep" then. gdb took it for the program
// a second time, at ld.so's address, and set every breakpoint there too, and dladdr(), dl_iterate_phdr()
// and dlopen() had the wrong name for ld.so. The entry gets a copy of the string.
static void keep_object_names(const char *area, const char *area_end) {
    extern struct r_debug _r_debug __attribute__((weak));
    struct r_debug *objects = &_r_debug;
    if (!objects) return;
    for (struct link_map *m = objects->r_map; m; m = m->l_next) {
        if (m->l_name < area || m->l_name >= area_end) continue;
        char *copy = strdup(m->l_name);
        if (copy) m->l_name = copy;
    }
}

// The command line of a program the loader runs is the loader's: "ld-linux-aarch64.so.1 --preload
// HOOK --library-path DIRS --argv0 sleep /bin/gnusleep 300". Every glibc program looked like the
// loader to what reads /proc/PID/cmdline (pidof and killall5 match the name in it, ps -o args and
// top show it, init scripts look for their daemon in it) (#116). The kernel keeps the strings the
// program was started with in one area of the stack and reads it back for cmdline, so the program's
// own arguments are moved to the start of that area and the rest of it is cleared: it reads
// "sleep\0300\0" and then NULs, as a program that sets its own title leaves it. The pointers that
// held the old strings are the ones in argv and program_invocation_name; both are set to the new
// ones. CORTEX_NO_CMDLINE_REWRITE=1 leaves the command line as the loader got it.
//
// The area is the end of the stack's strings: it ends where the environment starts (the kernel puts
// the environment strings right after the arguments), and it is as long as cmdline is. It is only
// touched when everything fits: it begins with the loader, argv's strings are in it in order and the
// last one ends it.
__attribute__((constructor(106))) static void cortex_present_cmdline(int argc, char **argv, char **envp) {
    if (argc < 1 || !argv || !argv[0] || !envp || !envp[0]) return;
    const char *off = cortex_libc_getenv("CORTEX_NO_CMDLINE_REWRITE");
    if (off && off[0] != '\0' && off[0] != '0') return;
    char *area_end = envp[0];
    ssize_t len = proc_self_cmdline_length();
    if (len < 2 || len > (4 << 20) || area_end[-1] != '\0') return;
    char *area = area_end - len;
    // the program's own strings are in the area, after something (the loader's)
    if (argv[0] <= area || argv[0] >= area_end) return;
    // ... in order, one after the other, and the last one ends it
    char *prev_end = argv[0];
    for (int i = 0; i < argc; i++) {
        char *a = argv[i];
        if (!a || a < prev_end || a >= area_end) return;
        prev_end = a + strlen(a) + 1;
        if (prev_end > area_end) return;
    }
    if (prev_end != area_end || argv[argc] != NULL) return;
    // what is in front is the loader's name and options; with none (a program the kernel started
    // itself) there is nothing to present
    if (!is_ldso_name(area) || strlen(area) + 1 > (size_t)(argv[0] - area)) return;

    // where the program is, while the command line still says so
    real_exe_from_cmdline();

    keep_object_names(area, area_end);

    char *old_name = program_invocation_name;
    size_t short_off = 0;
    if (old_name && program_invocation_short_name >= old_name && program_invocation_short_name <= old_name + strlen(old_name)) {
        short_off = (size_t)(program_invocation_short_name - old_name);
    }
    char *new_name = NULL;
    char *dst = area;
    for (int i = 0; i < argc; i++) {
        char *src = argv[i];
        size_t l = strlen(src) + 1;
        memmove(dst, src, l); // dst is never past src, and the strings after src are still where they were
        if (src == old_name) new_name = dst;
        argv[i] = dst;
        dst += l;
    }
    memset(dst, 0, (size_t)(area_end - dst));
    if (new_name) {
        program_invocation_name = new_name;
        program_invocation_short_name = new_name + short_off;
    }
}

// The auxiliary vector of a program ld.so started: ld.so corrected its own copy of it when it had loaded
// the program, and the kernel's, which debuggers read (traced_start.h), is brought up to it here. AT_EXECFN
// is the program's path, in memory that stays (ld.so left the first word of the command line there, which
// cortex_present_cmdline() has just moved). A program with several names (links to one file) is told the
// name it was started by, which only the command line has: the path is that of the file.
__attribute__((constructor(107))) static void cortex_present_auxv(int argc, char **argv, char **envp) {
    if (!envp) return;
    char **e = envp;
    while (*e) e++;
    // Read here and not with getauxval(), which finds nothing in glibc 2.35 for a program that ld.so was
    // given as an argument
    ElfW(auxv_t) *own = (ElfW(auxv_t) *)(e + 1), *kernel = NULL;
    char *kernel_path = NULL;
    for (int i = 0; i < 64 && own[i].a_type != AT_NULL; i++) {
        if (own[i].a_type == AT_CORTEX_KERNEL_AUXV) kernel = (ElfW(auxv_t) *)own[i].a_un.a_val;
        if (own[i].a_type == AT_CORTEX_KERNEL_EXECFN) kernel_path = (char *)own[i].a_un.a_val;
    }
    if (!kernel) return; // not started by the runner, or the environment is not where it was
    init_cortex_hook();
    real_exe_from_cmdline(); // when the command line was left as it is
    const char *path = g_real_exe;
    if (path[0] == '/') {
        size_t rlen = rootfs_prefix_len(path);
        if (rlen > 0 && path[rlen] == '/') path += rlen;
    }
    if (argc > 0 && argv && argv[0] && argv[0][0] != '\0' && argv[0][0] != '-') { // "-bash": a login shell
        const char *name = strrchr(argv[0], '/'), *file = strrchr(path, '/');
        if (!file || strcmp(name ? name + 1 : argv[0], file + 1) != 0) path = argv[0];
    }
    if (path[0] == '\0') return;
    if (kernel_path) put_execfn(kernel_path, path);
    for (ElfW(auxv_t) *a = own; a->a_type != AT_NULL; a++) {
        if (a->a_type == AT_EXECFN) a->a_un.a_val = (uintptr_t)path;
        if (a->a_type != AT_PHDR && a->a_type != AT_PHENT && a->a_type != AT_PHNUM && a->a_type != AT_ENTRY &&
            a->a_type != AT_BASE && a->a_type != AT_EXECFN) continue;
        for (ElfW(auxv_t) *k = kernel; k->a_type != AT_NULL; k++) {
            if (k->a_type == a->a_type) k->a_un.a_val = a->a_un.a_val;
        }
    }
}

// /proc/PID/exe of another program of Cortex's (#108). Every one is started through the runner
// (libcortex-exec.so) and the dynamic ones through ld.so as well, so the kernel names one of those for
// all of them: a program that looks for itself among the running ones by its file (pidof, a
// daemon's "stop" and "status") found none. The program is where the hook gave it to the runner:
// CORTEX_EXEC_BIN in the environment it started with, or the command line (argv[0], or the first word
// after ld.so's options). Its length in buf as readlink() gives it, or -1 to answer as the kernel does.
static ssize_t handle_proc_pid_exe(const char *path, char *buf, size_t bufsiz) {
    if (!path || strncmp(path, "/proc/", 6) != 0 || path[6] < '1' || path[6] > '9') return -1;
    const char *p = path + 6;
    int pid = 0;
    while (*p >= '0' && *p <= '9' && pid < 100000000) pid = pid * 10 + (*p++ - '0');
    if (strcmp(p, "/exe") != 0 || pid == getpid()) return -1;
    char real[PATH_MAX];
    char link[64];
    snprintf(link, sizeof(link), "/proc/%d/exe", pid);
    long n = cortex_libc_syscall(SYS_readlinkat, AT_FDCWD, link, real, sizeof(real) - 1);
    if (n <= 0) return -1;
    real[n] = '\0';
    const char *base = strrchr(real, '/');
    base = base ? base + 1 : real;
    if (strcmp(base, "libcortex-exec.so") != 0 && !is_ldso_name(real)) return -1;

    char *mem = (char *)malloc(65536);
    if (!mem) return -1;
    char prog[PATH_MAX];
    prog[0] = '\0';
    ssize_t len = read_proc_entries(pid, "environ", mem, 65536);
    // CORTEX_EXEC_BIN (the runner's program), else CORTEX_REAL_EXE (what the hook gave the program it
    // started through ld.so: its command line is the program's own, with no loader in it, since #116)
    const char *real_exe_env = NULL;
    for (ssize_t i = 0; len > 0 && i < len; i += (ssize_t)strlen(mem + i) + 1) {
        if (strncmp(mem + i, "CORTEX_EXEC_BIN=/", 17) == 0) {
            if (!is_ldso_name(mem + i + 16)) snprintf(prog, sizeof(prog), "%s", mem + i + 16);
            break;
        }
        if (strncmp(mem + i, "CORTEX_REAL_EXE=/", 17) == 0 && !is_ldso_name(mem + i + 16)) real_exe_env = mem + i + 16;
    }
    if (prog[0] == '\0' && real_exe_env) snprintf(prog, sizeof(prog), "%s", real_exe_env);
    if (prog[0] == '\0' && (len = read_proc_entries(pid, "cmdline", mem, 65536)) > 0) {
        int idx = 0, skip = 0, ldso = 0;
        for (ssize_t i = 0; i < len; i += (ssize_t)strlen(mem + i) + 1, idx++) {
            const char *a = mem + i;
            if (idx == 0) {
                if (!is_ldso_name(a)) {
                    if (a[0] == '/') snprintf(prog, sizeof(prog), "%s", a);
                    break;
                }
                ldso = 1;
            } else if (skip) {
                skip = 0;
            } else if (a[0] == '-' && a[1] == '-') {
                skip = strcmp(a, "--library-path") == 0 || strcmp(a, "--preload") == 0 || strcmp(a, "--audit") == 0 ||
                       strcmp(a, "--argv0") == 0 || strcmp(a, "--inhibit-rpath") == 0 ||
                       strcmp(a, "--glibc-hwcaps-prepend") == 0 || strcmp(a, "--glibc-hwcaps-mask") == 0;
            } else {
                if (ldso && a[0] == '/') snprintf(prog, sizeof(prog), "%s", a);
                break;
            }
        }
    }
    free(mem);
    if (prog[0] != '/') return -1;
    init_cortex_hook();
    const char *out = prog;
    size_t rlen = rootfs_prefix_len(prog);
    if (rlen > 0) {
        out = prog + rlen;
        if (out[0] == '\0') out = "/";
    }
    size_t l = strlen(out);
    if (l > bufsiz) l = bufsiz;
    memcpy(buf, out, l);
    return (ssize_t)l;
}

// How many directories the relative path p climbs above the one it starts from, by name ("../x" 1,
// "a/../../.." 2), or 0.
static int relative_path_climb(const char *p) {
    int depth = 0, lowest = 0;
    const char *c = p;
    while (*c) {
        while (*c == '/') c++;
        if (!*c) break;
        const char *e = c;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - c);
        if (n == 2 && c[0] == '.' && c[1] == '.') {
            if (--depth < lowest) lowest = depth;
        } else if (!(n == 1 && c[0] == '.')) {
            depth++;
        }
        c = e;
    }
    return -lowest;
}

// A relative path whose ".." reach the rootfs's "/" from a directory in the rootfs. Programs work
// out such paths against the directory as they see it, "/home/cortex/app", while the kernel follows
// them from the real one, a few directories deeper: gyp's "../../../../../../../data/data/<app>/...",
// made from the real path of a file in $HOME, ended in a directory under the rootfs and GNU make
// failed with "No such file or directory" (#98). Such a path is put together with the directory as
// the program sees it, as an absolute path, and mapped like one; any other is left to the kernel.
static const char *rewrite_climbing_relative_path(int dirfd, const char *path, char *buffer, size_t bufsize) {
    if (!path || path[0] == '/' || path[0] == '\0' || !strstr(path, "..")) return path;
    int climb = relative_path_climb(path);
    if (climb <= 0) return path;
    init_cortex_hook();
    if (g_cortex_root_len == 0) return path;
    char dir[PATH_MAX];
    long n;
    if (dirfd == AT_FDCWD) {
        n = syscall(SYS_getcwd, dir, sizeof(dir));
        if (n <= 0) return path;
        n = (long)strnlen(dir, sizeof(dir));
    } else {
        if (dirfd < 0) return path;
        char link[32];
        snprintf(link, sizeof(link), "/proc/self/fd/%d", dirfd);
        n = syscall(SYS_readlinkat, (long)AT_FDCWD, (long)link, (long)dir, (long)(sizeof(dir) - 1), 0L, 0L);
        if (n <= 0 || dir[0] != '/') return path;
        dir[n] = '\0';
    }
    size_t pre = rootfs_prefix_len(dir);
    if (pre == 0) return path;
    const char *vdir = dir + pre;
    int depth = 0;
    for (const char *c = vdir; *c; ) {
        while (*c == '/') c++;
        if (!*c) break;
        depth++;
        while (*c && *c != '/') c++;
    }
    // Above the directories under the rootfs's "/" the kernel and the program part ways; below it
    // they reach the same directory.
    if (climb < depth) return path;
    char joined[PATH_MAX];
    size_t used = cortex_append(joined, sizeof(joined), 0, "/", 1);
    used = cortex_append(joined, sizeof(joined), used, vdir, strlen(vdir));
    used = cortex_append(joined, sizeof(joined), used, "/", 1);
    size_t plen = strlen(path);
    if (used + plen >= sizeof(joined)) return path;
    cortex_append(joined, sizeof(joined), used, path, plen);
    normalize_path(joined);
    const char *r = rewrite_path_in_root(joined, buffer, bufsize);
    if (r == joined) {
        size_t jl = strlen(joined);
        if (jl >= bufsize) return path;
        memcpy(buffer, joined, jl + 1);
        return buffer;
    }
    return r;
}

static const char *rewrite_path(const char *path, char *buffer, size_t bufsize) {
    if (!path) return NULL;
    // A relative path is the kernel's to follow from the working directory, unless it reaches
    // the rootfs's "/" from there (see rewrite_climbing_relative_path).
    if (path[0] != '/') return rewrite_climbing_relative_path(AT_FDCWD, path, buffer, bufsize);
    init_cortex_hook();
    return rewrite_path_in_root(path, buffer, bufsize);
}

// rewrite_path for the path of an *at call: an absolute path is mapped, a relative one only when it
// reaches the rootfs's "/" from dirfd.
static const char *rewrite_path_at(int dirfd, const char *path, char *buffer, size_t bufsize) {
    if (!path) return NULL;
    if (path[0] == '/') return rewrite_path(path, buffer, bufsize);
    return rewrite_climbing_relative_path(dirfd, path, buffer, bufsize);
}

// Whether the rootfs keeps bin (pair CORTEX_USRMERGE_BIN) or sbin as a symlink into /usr, as
// Ubuntu 26.04 does. Checked once per process with one readlink().
static int rootfs_pair_is_merged(int pair) {
    static int known[3] = { 0, -1, -1 };
    if (known[pair] >= 0) return known[pair];
    static ssize_t (*orig_readlink)(const char *, char *, size_t) = NULL;
    if (!orig_readlink) orig_readlink = (ssize_t (*)(const char *, char *, size_t))dlsym(RTLD_NEXT, "readlink");
    const char *dir = (pair == CORTEX_USRMERGE_BIN) ? "/bin" : "/sbin";
    const char *usr_dir = (pair == CORTEX_USRMERGE_BIN) ? "usr/bin" : "usr/sbin";
    char path[PATH_MAX];
    char link[16];
    size_t n = cortex_append(path, sizeof(path), 0, g_cortex_root, g_cortex_root_len);
    cortex_append(path, sizeof(path), n, dir, strlen(dir));
    int saved_errno = errno;
    ssize_t len = orig_readlink ? orig_readlink(path, link, sizeof(link) - 1) : -1;
    errno = saved_errno;
    int merged = 0;
    if (len > 0) {
        link[len] = '\0';
        size_t ulen = strlen(usr_dir);
        merged = strncmp(link, usr_dir, ulen) == 0 && (link[ulen] == '\0' || (link[ulen] == '/' && link[ulen + 1] == '\0'));
    }
    known[pair] = merged;
    return merged;
}

// The other spelling of a missing rootfs path under bin/sbin, or NULL when there is none or both
// spellings reach the same directory (the retry could only fail again).
static const char *usrmerge_retry_path(const char *target, char *alt, size_t altsz) {
    const char *sub = get_rootfs_subpath(target);
    if (!sub) return NULL;
    int pair = usrmerge_alt_path(sub, alt, altsz);
    if (pair == 0 || rootfs_pair_is_merged(pair)) return NULL;
    return alt;
}

static const char *rewrite_unix_socket_path(const char *sun_path, char *out_buf, size_t out_size) {
    if (!sun_path || out_size == 0) return sun_path;
    // Abstract sockets start with null byte (\0); leave untouched
    if (sun_path[0] == '\0') {
        return sun_path;
    }

    char full[PATH_MAX];
    const char *rw = (sun_path[0] == '/') ? rewrite_path(sun_path, full, sizeof(full)) : sun_path;
    size_t rw_len = strlen(rw);

    // If rewritten path fits safely in sockaddr_un.sun_path (usually 108 bytes)
    if (rw_len < out_size) {
        strncpy(out_buf, rw, out_size - 1);
        out_buf[out_size - 1] = '\0';
        return out_buf;
    }

    // Path exceeds sockaddr_un 108-byte limit!
    // Deterministically hash the path into /tmp to guarantee it fits safely (< 80 bytes)
    // while remaining 100% deterministic between server and client.
    unsigned long long hash = 14695981039346656037ULL;
    for (const char *p = rw; *p; p++) {
        hash ^= (unsigned char)(*p);
        hash *= 1099511628211ULL;
    }

    init_cortex_hook();
    if (g_cortex_root[0] != '\0') {
        snprintf(out_buf, out_size, "%s/tmp/.ctx_sock_%016llx", g_cortex_root, hash);
    } else {
        snprintf(out_buf, out_size, "/tmp/.ctx_sock_%016llx", hash);
    }
    out_buf[out_size - 1] = '\0';
    return out_buf;
}

// Removes the short socket that a bind() to `target` made in its place (a path too long for
// sun_path, as rewrite_unix_socket_path() decides it: 108 bytes or more). Returns 1 when one was
// removed: the caller's unlink() of the long name then succeeds, though no file of that name is there
// (it failed with ENOENT, and servers that remove their old socket at start gave up).
static int unlink_mapped_unix_socket(const char *target) {
    if (!target) return 0;
    size_t t_len = strlen(target);
    if (t_len >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
        unsigned long long hash = 14695981039346656037ULL;
        for (const char *p = target; *p; p++) {
            hash ^= (unsigned char)(*p);
            hash *= 1099511628211ULL;
        }
        char short_path[PATH_MAX];
        init_cortex_hook();
        if (g_cortex_root[0] != '\0') {
            snprintf(short_path, sizeof(short_path), "%s/tmp/.ctx_sock_%016llx", g_cortex_root, hash);
        } else {
            snprintf(short_path, sizeof(short_path), "/tmp/.ctx_sock_%016llx", hash);
        }
        static int (*orig_unlink)(const char *) = NULL;
        if (!orig_unlink) orig_unlink = (int (*)(const char *))dlsym(RTLD_NEXT, "unlink");
        int saved_errno = errno;
        int removed = orig_unlink && orig_unlink(short_path) == 0;
        errno = saved_errno;
        return removed;
    }
    return 0;
}

#endif /* !CORTEX_HOST_TEST */
