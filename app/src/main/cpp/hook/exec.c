// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// execve() and posix_spawn(): rootfs programs through ld.so with the hook, scripts through their
// interpreter, Android programs with Android's environment.

#ifndef CORTEX_HOST_TEST

// Runs before every exec, mostly in a child a shell has just forked: the copies write only the
// string (cortex_copy_cstr), not the whole PATH_MAX buffer, since each page written there is a
// copy-on-write fault.
static void resolve_symlinks(const char *path, char *out, size_t out_size, int depth) {
    if (!path || !out || out_size == 0) return;
    cortex_copy_cstr(out, out_size, path);
    if (depth > 8) return;

    char link_target[PATH_MAX];
    ssize_t len = readlink(path, link_target, sizeof(link_target) - 1);
    if (len < 0) return;
    link_target[len] = '\0';

    char next_path[PATH_MAX];
    if (link_target[0] == '/') {
        char rw_buf[PATH_MAX];
        const char *rewritten = rewrite_path(link_target, rw_buf, sizeof(rw_buf));
        cortex_copy_cstr(next_path, sizeof(next_path), rewritten);
    } else {
        const char *slash = strrchr(path, '/');
        if (slash) {
            size_t dir_len = (size_t)(slash - path);
            if (dir_len > sizeof(next_path) - 1) dir_len = sizeof(next_path) - 1;
            memcpy(next_path, path, dir_len);
            next_path[dir_len] = '\0';
            size_t n = cortex_append(next_path, sizeof(next_path), dir_len, "/", 1);
            cortex_append(next_path, sizeof(next_path), n, link_target, (size_t)len);
        } else {
            cortex_copy_cstr(next_path, sizeof(next_path), link_target);
        }
    }
    resolve_symlinks(next_path, out, out_size, depth + 1);
}

static char **ensure_hook_in_envp(char *const envp[], const char *real_exe) {
    return prepare_cortex_env(envp, real_exe);
}

// The file whose header decides how to start `target`: the symlink-resolved ELF (so ld.so and
// /proc/self/exe see the real program, as with the kernel), else `target` itself (scripts,
// links to ld.so). `probe` describes the returned file.
static const char *select_exec_target(const char *target, char *resolved, size_t resolved_size, struct exec_probe *probe) {
    resolve_symlinks(target, resolved, resolved_size, 0);
    // Only cortex-desktop on a translated emulator requests this (#138).
    // Both callers have already mapped target into the rootfs. Leave explicit
    // dash, custom sh interpreters and argv[0] (Bash's sh mode) alone.
    const char *guest = target + g_cortex_root_len;
    if (!strcmp(guest, "/bin/sh") || !strcmp(guest, "/usr/bin/sh")) {
        const char *shell = strip_cortex_root(resolved);
        const char *flag = cortex_libc_getenv("CORTEX_DESKTOP_BASH");
        if (flag && !strcmp(flag, "1") &&
            (!strcmp(shell, "/bin/dash") || !strcmp(shell, "/usr/bin/dash"))) {
            // The two names have the same length. Fall back if Bash is absent.
            char *name = strrchr(resolved, '/') + 1;
            memcpy(name, "bash", 4);
            if (access(resolved, X_OK) != 0) memcpy(name, "dash", 4);
        }
    }
    probe_exec_file(resolved, probe);
    if (probe->is_elf && !is_ld_linux(resolved)) return resolved;
    if (strcmp(resolved, target) != 0) {
        struct exec_probe target_probe;
        probe_exec_file(target, &target_probe);
        // Keep the resolved probe when target is an unrewritten absolute symlink inside rootfs.
        if (target_probe.n >= 0) *probe = target_probe;
    }
    return target;
}

// The library children get with --preload: the one this process runs from, so that a program
// always starts with the same build as its parent, else the first of usr/lib and lib that exists;
// NULL if neither does.
// The path dladdr() finds is kept (it does not change): set once, read by every later exec, and
// set before a fork by prepare_exec_in_parent() so that the children only read it.
static char g_hook_library[PATH_MAX];
static int g_hook_library_known = 0;

static const char *cortex_hook_library(char *buf, size_t bufsz) {
    static const char usr_lib[] = "/usr/lib/libcortex-hook.so";
    static const char lib[] = "/lib/libcortex-hook.so";
    if (__atomic_load_n(&g_hook_library_known, __ATOMIC_ACQUIRE)) return g_hook_library;
    Dl_info info;
    if (dladdr((void *)cortex_hook_library, &info) && info.dli_fname && info.dli_fname[0] == '/' &&
        strlen(info.dli_fname) < sizeof(g_hook_library)) {
        // loaded from there, so it exists
        cortex_copy_cstr(g_hook_library, sizeof(g_hook_library), info.dli_fname);
        __atomic_store_n(&g_hook_library_known, 1, __ATOMIC_RELEASE);
        return g_hook_library;
    }
    size_t n = cortex_append(buf, bufsz, 0, g_cortex_root, g_cortex_root_len);
    cortex_append(buf, bufsz, n, usr_lib, sizeof(usr_lib) - 1);
    if (access(buf, F_OK) == 0) return buf;
    n = cortex_append(buf, bufsz, 0, g_cortex_root, g_cortex_root_len);
    cortex_append(buf, bufsz, n, lib, sizeof(lib) - 1);
    return access(buf, F_OK) == 0 ? buf : NULL;
}

// ld.so does not need the exec bit on the program it loads, but other tools look at it: set
// it as the old access(X_OK)/chmod() pair did, using the mode the probe already has.
static void ensure_exec_bit(const char *path, mode_t mode) {
    if (S_ISDIR(mode) || (mode & 0111) != 0) return;
    if (strstr(path, "/bin/") || strstr(path, "/sbin/")) return;
    chmod(path, 0755);
}

// Rootfs path of a "#!" interpreter; a missing /bin/sh falls back to Android's shell.
static const char *shebang_interpreter(const char *interp, char *buf, size_t bufsz) {
    const char *rewritten = rewrite_path(interp, buf, bufsz);
    if (strcmp(interp, "/bin/sh") == 0 && access(rewritten, F_OK) != 0 && access("/system/bin/sh", X_OK) == 0) {
        return "/system/bin/sh";
    }
    return rewritten;
}

static const char *exec_prog_name(const char *target) {
    const char *slash = strrchr(target, '/');
    return slash ? slash + 1 : target;
}

// Hook execve
typedef int (*orig_execve_f_type)(const char *filename, char *const argv[], char *const envp[]);

// glibc's execve(), looked up once (also by prepare_exec_in_parent() before a fork)
static orig_execve_f_type g_orig_execve = NULL;

static orig_execve_f_type real_execve(void) {
    orig_execve_f_type f = __atomic_load_n(&g_orig_execve, __ATOMIC_RELAXED);
    if (!f) {
        f = (orig_execve_f_type)dlsym(RTLD_NEXT, "execve");
        __atomic_store_n(&g_orig_execve, f, __ATOMIC_RELAXED);
    }
    return f;
}

// prepare_exec_in_parent() rehearses an exec in the parent: everything up to the execve() itself,
// which this then skips. Only in the thread that rehearses: another thread's exec at that moment
// is a real one.
static int g_exec_rehearsal = 0;
static pthread_t g_exec_rehearsal_thread;

static int in_exec_rehearsal(void) {
    return __atomic_load_n(&g_exec_rehearsal, __ATOMIC_ACQUIRE) &&
           pthread_equal(pthread_self(), g_exec_rehearsal_thread);
}

// Copies envp while appending/replacing CORTEX_EXEC_BIN=<path> so libcortex-exec.so maps `path` while
// preserving argv[0] for static binaries whose argv[0] differs from `path`.
static char **env_with_exec_bin(char *const envp[], const char *path) {
    int count = 0;
    while (envp && envp[count]) count++;
    char **out = (char **)malloc(sizeof(char *) * (size_t)(count + 2));
    if (!out) return NULL;
    int dst = 0;
    for (int i = 0; i < count; i++) {
        if (strncmp(envp[i], "CORTEX_EXEC_BIN=", 16) == 0) continue;
        out[dst++] = envp[i];
    }
    size_t plen = strlen(path);
    char *kv = (char *)malloc(16 + plen + 1);
    if (!kv) {
        free(out);
        return NULL;
    }
    memcpy(kv, "CORTEX_EXEC_BIN=", 16);
    memcpy(kv + 16, path, plen + 1);
    out[dst++] = kv;
    out[dst] = NULL;
    return out;
}

static void free_exec_bin_env(char **env) {
    if (!env) return;
    int i = 0;
    while (env[i]) i++;
    if (i > 0 && strncmp(env[i - 1], "CORTEX_EXEC_BIN=", 16) == 0) free(env[i - 1]);
    free(env);
}

static const char *cortex_exec_runner(void) {
    if (g_exec_runner[0] != '\0') return g_exec_runner;
    const char *r = getenv("CORTEX_EXEC_RUNNER");
    return (r && r[0] != '\0') ? r : NULL;
}

// The environment of a program that loads its own loader (relinterp_lib_path): its library
// directories first in LD_LIBRARY_PATH, and no LD_PRELOAD (the hook is a glibc library: the musl
// loader failed on it, "__memcpy_chk: symbol not found"). A new array, with one new string in
// *added; the others are envp's. NULL when the program is not one of them.
static char **env_for_relinterp(const char *program, char *const envp[], char **added) {
    *added = NULL;
    char dirs[PATH_MAX * 4];
    if (!relinterp_lib_path(program, dirs, sizeof(dirs))) return NULL;
    int count = 0;
    const char *old = NULL;
    while (envp && envp[count]) {
        if (strncmp(envp[count], "LD_LIBRARY_PATH=", 16) == 0) old = envp[count] + 16;
        count++;
    }
    char **env = calloc((size_t)count + 2, sizeof(char *));
    size_t size = 16 + strlen(dirs) + (old && old[0] ? 1 + strlen(old) : 0) + 1;
    char *lib = malloc(size);
    if (!env || !lib) {
        free(env);
        free(lib);
        return NULL;
    }
    snprintf(lib, size, "LD_LIBRARY_PATH=%s%s%s", dirs, old && old[0] ? ":" : "", old && old[0] ? old : "");
    int dst = 0;
    for (int i = 0; i < count; i++) {
        if (strncmp(envp[i], "LD_PRELOAD=", 11) == 0 || strncmp(envp[i], "LD_LIBRARY_PATH=", 16) == 0) continue;
        env[dst++] = envp[i];
    }
    env[dst++] = lib;
    env[dst] = NULL;
    *added = lib;
    return env;
}

static int run_execve(orig_execve_f_type f, const char *path, char *const argv[], char *const envp[], int use_runner) {
    if (in_exec_rehearsal()) {
        errno = 0;
        return 0;
    }
    if (use_runner && is_in_cortex_root(path)) {
        const char *runner = cortex_exec_runner();
        if (runner) {
            int r;
            if (argv && argv[0] && strcmp(argv[0], path) == 0) {
                r = f(runner, argv, envp);
            } else {
                char **bin_env = env_with_exec_bin(envp, path);
                if (bin_env) {
                    r = f(runner, argv, bin_env);
                    int saved = errno;
                    free_exec_bin_env(bin_env);
                    errno = saved;
                } else {
                    errno = ENOMEM;
                    r = -1;
                }
            }
            if (r == 0 || (errno != ENOENT && errno != EACCES)) return r;
        }
    }
    return f(path, argv, envp);
}

// Scripts interpreted inside Ubuntu must receive the Ubuntu-visible path rather than the
// Android backing path ($CORTEX_ROOT/...), so symlinks and ESM module URLs do not leak it (#81).
static int target_is_symlink(const char *path) {
    if (!path || path[0] == '\0') return 0;
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

static const char *script_arg_path(const char *caller_path, const char *target, const char *rewritten_interp) {
    return script_arg_path_for(caller_path, target, is_host_interpreter(rewritten_interp), target_is_symlink(target));
}

// ldconfig writes no cache in Cortex (its cache is for paths that ld.so opens without the hook), but the
// exec code reads /etc/ld.so.conf(.d) again when /etc/ld.so.cache changes: "sudo ldconfig" after an
// edit of a .conf file marks it changed, as the real ldconfig would by writing it.
static void ldconfig_mark_cache(void) {
    if (g_cortex_root[0] == '\0') return;
    // what the real one does for its cache: the libraries are read (their RUNPATH), see runpath_conf_refresh()
    runpath_conf_refresh();
    char path[PATH_MAX];
    size_t n = cortex_append(path, sizeof(path), 0, g_cortex_root, g_cortex_root_len);
    cortex_append(path, sizeof(path), n, "/etc/ld.so.cache", 16);
    int fd = (int)syscall(SYS_openat, AT_FDCWD, path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return;
    syscall(SYS_utimensat, fd, NULL, NULL, 0);
    syscall(SYS_close, fd);
}

static int is_ldconfig_name(const char *name) {
    return strcmp(name, "ldconfig") == 0 || strcmp(name, "ldconfig.real") == 0;
}

// ldconfig -p (--print-cache): the libraries are listed, nothing is written
static int ldconfig_wants_list(char *const argv[]) {
    for (int i = 1; argv && argv[0] && argv[i]; i++) {
        if (strcmp(argv[i], "--print-cache") == 0) return 1;
        if (argv[i][0] == '-' && argv[i][1] != '-' && strchr(argv[i], 'p')) return 1;
    }
    return 0;
}

// Ubuntu's own sudo and su (packages sudo, util-linux) cannot work in an app: they need setuid
// root, and Android starts every app with "no new privileges". Cortex's sudo and su are scripts in
// /usr/local/bin, which come first in the PATH a session starts with; a PATH that puts /bin or
// /usr/bin first (a line some installer added to ~/.bashrc) found Ubuntu's instead: "sudo: The
// 'no new privileges' flag is set" (#96). Whatever the PATH, starting one of those two programs
// starts Cortex's. `path` is absolute (Ubuntu's or Android's spelling); the wrapper's Ubuntu path is
// returned, or NULL to start `path` itself. Only an ELF file is replaced: a script put there on
// purpose is left alone.
static const char *privileged_wrapper(const char *path, char *buf, size_t bufsz) {
    if (!path || g_cortex_root_len == 0) return NULL;
    size_t pre = rootfs_prefix_len(path);
    // "//bin/sudo" and "/usr//bin/./sudo" name it too
    char norm[PATH_MAX];
    size_t k = 0;
    for (const char *c = path + pre; *c && k < sizeof(norm) - 1; c++) {
        if (*c == '/' && c[1] == '/') continue;
        if (*c == '/' && c[1] == '.' && (c[2] == '/' || c[2] == '\0')) { c++; continue; }
        norm[k++] = *c;
    }
    norm[k] = '\0';
    const char *u = norm;
    if (u[0] != '/') return NULL;
    const char *base = strrchr(u, '/');
    if (!base) return NULL;
    size_t dirlen = (size_t)(base - u);
    base++;
    if (strcmp(base, "sudo") != 0 && strcmp(base, "su") != 0) return NULL;
    if (!((dirlen == 4 && strncmp(u, "/bin", 4) == 0) || (dirlen == 8 && strncmp(u, "/usr/bin", 8) == 0) ||
          (dirlen == 5 && strncmp(u, "/sbin", 5) == 0) || (dirlen == 9 && strncmp(u, "/usr/sbin", 9) == 0)))
        return NULL;
    char real[PATH_MAX];
    size_t n = cortex_append(real, sizeof(real), 0, g_cortex_root, g_cortex_root_len);
    n = cortex_append(real, sizeof(real), n, u, strlen(u));
    if (n == 0 || n >= sizeof(real) - 1) return NULL;
    int fd = (int)syscall(SYS_openat, AT_FDCWD, real, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    unsigned char magic[4] = {0};
    ssize_t got = syscall(SYS_read, fd, magic, sizeof(magic));
    syscall(SYS_close, fd);
    if (got != 4 || memcmp(magic, "\x7f" "ELF", 4) != 0) return NULL;
    int w = snprintf(buf, bufsz, "/usr/local/bin/%s", base);
    if (w <= 0 || (size_t)w >= bufsz) return NULL;
    n = cortex_append(real, sizeof(real), 0, g_cortex_root, g_cortex_root_len);
    n = cortex_append(real, sizeof(real), n, buf, (size_t)w);
    if (n == 0 || n >= sizeof(real) - 1) return NULL;
    if (syscall(SYS_faccessat, AT_FDCWD, real, F_OK) != 0) return NULL;
    return buf;
}

// A program that starts itself again names it /proc/self/exe (Chromium's child processes, container
// tools, programs that change their command line). For the kernel that is Cortex's runner, which was
// told to run itself: "cortex-exec: cannot open target ELF" (#127). The program's own file is started
// instead, as readlink() names it, and for /proc/PID/exe that of the other program. `buf` holds the
// result; NULL for every other path.
static const char *program_of_proc_exe(const char *path, char *buf, size_t size) {
    if (!path || strncmp(path, "/proc/", 6) != 0) return NULL;
    size_t len = strlen(path);
    if (len < 11 || strcmp(path + len - 4, "/exe") != 0) return NULL;
    int saved_errno = errno;
    ssize_t n = readlink(path, buf, size - 1);
    errno = saved_errno;
    if (n <= 0 || buf[0] != '/') return NULL;
    buf[n] = '\0';
    return buf;
}

static int cortex_execve(const char *filename, char *const argv[], char *const envp[], int depth) {
    orig_execve_f_type orig_execve = real_execve();
    if (!orig_execve) {
        errno = ENOSYS;
        return -1;
    }

    // Scripts get the path exactly as the caller wrote it ("./x.sh" stays "./x.sh" in $0),
    // like the kernel would pass it; routing below uses the absolute form.
    const char *caller_path = filename;
    char abs_buf[PATH_MAX];
    filename = absolutize_exec_path(filename, abs_buf, sizeof(abs_buf));

    init_cortex_hook();
    char program_buf[PATH_MAX];
    const char *program = program_of_proc_exe(filename, program_buf, sizeof(program_buf));
    if (program) filename = caller_path = program;
    char wrapper_buf[64];
    const char *wrapper = privileged_wrapper(filename, wrapper_buf, sizeof(wrapper_buf));
    if (wrapper) filename = caller_path = wrapper;

    char buf[PATH_MAX];
    const char *target = hl_to_exec(rewrite_path(filename, buf, sizeof(buf)), buf);

    const char *f_base = (filename != NULL) ? strrchr(filename, '/') : NULL;
    f_base = (f_base != NULL) ? f_base + 1 : (filename != NULL ? filename : "");

    const char *prog_name = strrchr(target, '/');
    prog_name = (prog_name != NULL) ? prog_name + 1 : target;

    // Intercept utilities that fail or cause issues in unprivileged Android environment
    if (strcmp(f_base, "ldconfig") == 0 ||
        strcmp(f_base, "ldconfig.real") == 0 ||
        strcmp(f_base, "systemd-machine-id-setup") == 0 ||
        strcmp(f_base, "systemd-tmpfiles") == 0 ||
        strcmp(f_base, "start-stop-daemon") == 0 ||
        strcmp(f_base, "mandb") == 0 ||
        strcmp(f_base, "mandb.real") == 0 ||
        strcmp(f_base, "update-mime-database") == 0 ||
        strcmp(f_base, "update-desktop-database") == 0 ||
        strcmp(f_base, "install-info") == 0 ||
        strcmp(f_base, "install-sgmlcatalog") == 0 ||
        strcmp(prog_name, "ldconfig") == 0 ||
        strcmp(prog_name, "ldconfig.real") == 0 ||
        strcmp(prog_name, "systemd-machine-id-setup") == 0 ||
        strcmp(prog_name, "systemd-tmpfiles") == 0 ||
        strcmp(prog_name, "start-stop-daemon") == 0 ||
        strcmp(prog_name, "mandb") == 0 ||
        strcmp(prog_name, "mandb.real") == 0 ||
        strcmp(prog_name, "update-mime-database") == 0 ||
        strcmp(prog_name, "update-desktop-database") == 0 ||
        strcmp(prog_name, "install-info") == 0 ||
        strcmp(prog_name, "install-sgmlcatalog") == 0) {
        if (is_ldconfig_name(f_base) || is_ldconfig_name(prog_name)) {
            if (ldconfig_wants_list(argv)) ldconfig_print_cache();
            else ldconfig_mark_cache();
        }
        _exit(0);
    }
    if (strcmp(f_base, "mountpoint") == 0 || strcmp(prog_name, "mountpoint") == 0) {
        int is_virtual_fs = 0;
        for (int i = 1; argv && argv[i]; i++) {
            if (strcmp(argv[i], "/proc") == 0 || strcmp(argv[i], "/proc/") == 0 ||
                strcmp(argv[i], "/sys") == 0 || strcmp(argv[i], "/sys/") == 0 ||
                strcmp(argv[i], "/dev") == 0 || strcmp(argv[i], "/dev/") == 0 ||
                strcmp(argv[i], "/dev/pts") == 0) {
                is_virtual_fs = 1;
                break;
            }
        }
        if (is_virtual_fs) {
            _exit(0);
        }
    }
    if (strcmp(f_base, "policy-rc.d") == 0 || strcmp(prog_name, "policy-rc.d") == 0) {
        _exit(101);
    }

    // A static program inside the rootfs, to be made safe to start (prepare_static_program)
    const char *static_elf = NULL;
    char resolved_target[PATH_MAX];

    // Only intercept binaries/scripts within CORTEX_ROOT
    if (g_cortex_root[0] != '\0' && strncmp(target, g_cortex_root, g_cortex_root_len) == 0) {
        struct exec_probe probe;
        const char *elf_target = select_exec_target(target, resolved_target, sizeof(resolved_target), &probe);
        if (probe.is_elf && !probe.is_dynamic) static_elf = elf_target;
        // A Go program built for Android asks for Android's linker (#42), and one built with cgo for
        // the rootfs's (#101), so they are started like the dynamic ones, but they make their own
        // system calls: they get the code of the static Go programs
        if (probe.is_dynamic && probe.e_machine == 183 /* EM_AARCH64 */) prepare_static_program_ex(elf_target, 1);

        // 1. Transparently route dynamically linked glibc ELF binaries through ld.so
        // Note: Statically linked binaries (PT_INTERP absent, e.g. Meta Muse Code) must execute directly!
        if (probe.is_dynamic) {
            char ld_so[PATH_MAX];
            ld_so[0] = '\0';
            if (find_dynamic_linker_for_machine(g_cortex_root, probe.e_machine, ld_so, sizeof(ld_so)) && strcmp(elf_target, ld_so) != 0) {
                ensure_exec_bit(elf_target, probe.mode);

                // /proc/self/exe of the new program; put back if the exec fails, as this process
                // goes on as the program it was
                char prev_real_exe[sizeof(g_real_exe)];
                memcpy(prev_real_exe, g_real_exe, sizeof(prev_real_exe));
                if (!in_exec_rehearsal()) cortex_copy_cstr(g_real_exe, sizeof(g_real_exe), elf_target);

                char hook_buf[PATH_MAX];
                const char *hook_so = cortex_hook_library(hook_buf, sizeof(hook_buf));
                char ld_lib_path[PATH_MAX * 6];
                build_ld_library_path(envp, probe.runpath, probe.runpath_is_rpath, elf_target, ld_lib_path, sizeof(ld_lib_path));
                char **new_argv = build_ldso_argv(ld_so, hook_so, ld_lib_path, elf_target, exec_prog_name(target), argv);
                if (!new_argv) {
                    errno = ENOMEM;
                    return -1;
                }
                char **new_env = ensure_hook_in_envp(envp, elf_target);
                int ret = run_execve(orig_execve, ld_so, new_argv, new_env, 1);
                if (errno == EACCES && chmod(ld_so, 0755) == 0) {
                    // ld.so without its exec bit (an unusual restore): fix it once and retry
                    ret = run_execve(orig_execve, ld_so, new_argv, new_env, 1);
                }
                int saved_errno = errno;
                if (!in_exec_rehearsal()) memcpy(g_real_exe, prev_real_exe, sizeof(g_real_exe));
                free(new_argv);
                free_modified_env(new_env, envp);
                errno = saved_errno;
                return ret;
            }
        }

        // ld.so started directly (ldd, "ld.so --list PROGRAM", "ld.so PROGRAM"): the program it loads
        // gets the --library-path a start of its own gets, or ldd reports its libraries as not found,
        // and its path mapped into the rootfs, since ld.so opens it without the hook
        if (probe.is_elf && !probe.is_dynamic && is_ld_linux(elf_target)) {
            int caller_lib_path = 0;
            int pi = ldso_program_index(argv, &caller_lib_path);
            if (pi > 0 && caller_lib_path) {
                // the caller's own --library-path stays as it is; only the program is mapped (when it is
                // in the rootfs: a caller can also name a file by its real path)
                char prog_buf[PATH_MAX];
                const char *prog = argv[pi];
                if (prog[0] == '/') {
                    const char *mapped = rewrite_path(prog, prog_buf, sizeof(prog_buf));
                    int fd = mapped != prog ? (int)syscall(SYS_openat, AT_FDCWD, mapped, O_PATH | O_CLOEXEC) : -1;
                    if (fd >= 0) {
                        syscall(SYS_close, fd);
                        prog = mapped;
                    }
                }
                int argc = 0;
                while (argv[argc]) argc++;
                char **new_argv = (char **)malloc(sizeof(char *) * (size_t)(argc + 1));
                if (!new_argv) {
                    errno = ENOMEM;
                    return -1;
                }
                for (int i = 0; i <= argc; i++) new_argv[i] = argv[i];
                new_argv[pi] = (char *)prog;
                prepare_static_program(static_elf); // ld.so is a static program itself
                char **cortex_env = prepare_cortex_env(envp, target);
                int ret = run_execve(orig_execve, static_elf, new_argv, cortex_env, 1);
                int saved_errno = errno;
                free_modified_env(cortex_env, envp);
                free(new_argv);
                errno = saved_errno;
                return ret;
            }
            if (pi > 0) {
                char prog_buf[PATH_MAX];
                const char *prog = argv[pi][0] == '/' ? rewrite_path(argv[pi], prog_buf, sizeof(prog_buf)) : argv[pi];
                struct exec_probe prog_probe;
                probe_exec_file(prog, &prog_probe);
                char ld_lib_path[PATH_MAX * 6];
                build_ld_library_path(envp, prog_probe.runpath, prog_probe.runpath_is_rpath,
                                      prog[0] == '/' ? prog : NULL, ld_lib_path, sizeof(ld_lib_path));
                int argc = 0;
                while (argv[argc]) argc++;
                char **new_argv = (char **)malloc(sizeof(char *) * (size_t)(argc + 3));
                if (!new_argv) {
                    errno = ENOMEM;
                    return -1;
                }
                new_argv[0] = argv[0];
                new_argv[1] = (char *)"--library-path";
                new_argv[2] = ld_lib_path;
                for (int i = 1; i <= argc; i++) new_argv[i + 2] = argv[i];
                new_argv[pi + 2] = (char *)prog; // ld.so opens it itself: "ldd /usr/bin/adb" as well
                prepare_static_program(static_elf); // ld.so is a static program itself
                char **cortex_env = prepare_cortex_env(envp, target);
                int ret = run_execve(orig_execve, static_elf, new_argv, cortex_env, 1);
                int saved_errno = errno;
                free_modified_env(cortex_env, envp);
                free(new_argv);
                errno = saved_errno;
                return ret;
            }
        }

        // 2. Handle scripts with shebang lines (e.g., #!/bin/sh, #!/usr/bin/perl)
        if (!probe.is_elf && probe.n >= 2 && probe.hdr[0] == '#' && probe.hdr[1] == '!') {
            char *interp;
            char *interp_arg;
            parse_shebang(probe.hdr, &interp, &interp_arg);
            char interp_buf[PATH_MAX];
            const char *rewritten_interp = shebang_interpreter(interp, interp_buf, sizeof(interp_buf));
            const char *script = script_arg_path(caller_path, target, rewritten_interp);
            char **new_argv = build_script_argv(strip_cortex_root(rewritten_interp), interp_arg, script, argv);
            if (!new_argv) {
                errno = ENOMEM;
                return -1;
            }
            int ret;
            if (is_host_interpreter(rewritten_interp)) {
                char **sys_env = clean_env_for_system(envp);
                ret = run_execve(orig_execve, rewritten_interp, new_argv, sys_env, 0);
                int saved_errno = errno;
                free_modified_env(sys_env, envp);
                errno = saved_errno;
            } else if (depth >= CORTEX_MAX_SHEBANG_DEPTH) {
                errno = ELOOP;
                ret = -1;
            } else {
                ret = cortex_execve(rewritten_interp, new_argv, envp, depth + 1);
            }
            free(new_argv);
            return ret;
        }

        // 3. Neither a program nor a script (empty, or a script without "#!"): ENOEXEC, as on Linux,
        // so that execvp() and the shell run it with /bin/sh (#117)
        if (exec_format_unknown(elf_target, &probe)) {
            errno = ENOEXEC;
            return -1;
        }
    } else {
        // Any binary outside CORTEX_ROOT is an Android host binary (e.g. /system/bin/su, /sbin/su, /data/adb/...)
        char **sys_env = clean_env_for_system(envp);
        int ret = run_execve(orig_execve, target, argv, sys_env, 0);
        int saved_errno = errno;
        free_modified_env(sys_env, envp);
        errno = saved_errno;
        return ret;
    }

    if (static_elf) prepare_static_program(static_elf);
    char **cortex_env = prepare_cortex_env(envp, target);
    const char *exec_path = static_elf ? static_elf : target;
    char *relinterp_added = NULL;
    char **relinterp_env = static_elf ? env_for_relinterp(static_elf, cortex_env, &relinterp_added) : NULL;
    int ret = run_execve(orig_execve, exec_path, argv, relinterp_env ? relinterp_env : cortex_env, static_elf != NULL);
    int relinterp_errno = errno;
    free(relinterp_env);
    free(relinterp_added);
    errno = relinterp_errno;
    int saved_errno = errno;
    free_modified_env(cortex_env, envp);
    errno = saved_errno;
    return ret;
}

int execve(const char *filename, char *const argv[], char *const envp[]) {
    return cortex_execve(filename, argv, envp, 0);
}

// fexecve() and execveat(): the kernel would start the file itself, which is not possible for one
// in the app's storage (no exec from it for apps on Android 10 and newer; a dynamic program would
// also ask for an ld.so that Android does not have). A file with a name (sudo starts the command
// through its descriptor) is started by that name, like execve(); a nameless one (memfd) is left
// to the kernel.
// The path of a rootfs file or directory that `fd` refers to, when the file at that path is still the
// one the descriptor refers to (same device and inode, a regular file or, with want_dir, a directory):
// otherwise 0, and the call is left to the kernel.
static int exec_by_fd_path(int fd, int want_dir, char *out, size_t outsz) {
    struct stat fst;
    if (fstat(fd, &fst) != 0) return 0;
    if (want_dir ? !S_ISDIR(fst.st_mode) : !S_ISREG(fst.st_mode)) return 0;
    char link[64];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = (ssize_t)syscall(SYS_readlinkat, (long)AT_FDCWD, (long)link, (long)out, (long)(outsz - 1), 0L, 0L);
    if (n <= 0) return 0;
    out[n] = '\0';
    if (out[0] != '/' || strstr(out, " (deleted)") != NULL) return 0;
    init_cortex_hook();
    if (rootfs_prefix_len(out) == 0) return 0;
    struct stat pst;
    if (stat(out, &pst) != 0 || pst.st_dev != fst.st_dev || pst.st_ino != fst.st_ino) return 0;
    return 1;
}

int fexecve(int fd, char *const argv[], char *const envp[]) {
    char path[PATH_MAX];
    if (exec_by_fd_path(fd, 0, path, sizeof(path))) return cortex_execve(path, argv, envp, 0);
    static int (*orig)(int, char *const[], char *const[]) = NULL;
    if (!orig) orig = (int (*)(int, char *const[], char *const[]))dlsym(RTLD_NEXT, "fexecve");
    if (!orig) {
        errno = ENOSYS;
        return -1;
    }
    return orig(fd, argv, envp);
}

#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif

int execveat(int dirfd, const char *pathname, char *const argv[], char *const envp[], int flags) {
    // Only what the kernel knows is routed; anything else gets the kernel's answer (EINVAL)
    if (pathname && (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) == 0) {
        if (pathname[0] == '/') {
            if (!(flags & AT_SYMLINK_NOFOLLOW)) return cortex_execve(pathname, argv, envp, 0);
        } else if (pathname[0] == '\0') {
            // the descriptor itself: a regular file (a symlink opened with O_PATH | O_NOFOLLOW stays
            // with the kernel, which refuses it)
            char path[PATH_MAX];
            if ((flags & AT_EMPTY_PATH) && exec_by_fd_path(dirfd, 0, path, sizeof(path)))
                return cortex_execve(path, argv, envp, 0);
        } else if (!(flags & AT_SYMLINK_NOFOLLOW)) {
            if (dirfd == AT_FDCWD) return cortex_execve(pathname, argv, envp, 0);
            char dir[PATH_MAX];
            if (exec_by_fd_path(dirfd, 1, dir, sizeof(dir))) {
                char path[PATH_MAX];
                int n = snprintf(path, sizeof(path), "%s/%s", dir, pathname);
                if (n > 0 && (size_t)n < sizeof(path)) return cortex_execve(path, argv, envp, 0);
            }
        }
    }
    return (int)cortex_libc_syscall(SYS_execveat, (long)dirfd, (long)pathname, (long)argv, (long)envp, (long)flags, 0L);
}

// ---- fork() ---------------------------------------------------------------------------------
// A shell (and make, dpkg, perl, ...) starts a program with fork() and then execve() in the child.
// What the exec code above needs for the first time in a process (glibc's execve, fstat and readlink
// behind the hooks, the rootfs' ld.so, the path of this library) it found in the child, where every
// page it writes is a copy of the parent's: some 40 copy-on-write faults before each program even
// started, where a shell's child without the hook has fewer than ten. Now the parent finds them at
// its first fork(), and the children inherit them and only read them. At its eighth fork() the
// parent also rehearses an exec (everything but the execve() itself), which binds the calls the
// exec code makes and touches the code it runs. That costs about as much as it saves in four
// children, so only a process that keeps forking (a shell running a loop or a long script, make,
// dpkg) does it; one that forks a few times (sh -c with a pipe) does not pay for it.
#define CORTEX_FORKS_BEFORE_REHEARSAL 8
static int g_exec_prepared = 0;   // 1 after the first fork(), 2 after the rehearsal
static pthread_mutex_t g_exec_prepare_lock = PTHREAD_MUTEX_INITIALIZER;

static void rehearse_exec(void) {
    static const char rehearsal_target[] = "/usr/bin/true";
    char target_buf[PATH_MAX];
    const char *target = rewrite_path(rehearsal_target, target_buf, sizeof(target_buf));
    struct exec_probe probe;
    // A dynamic program only: it takes the one way through cortex_execve() that ends in run_execve()
    probe_exec_file(target, &probe);
    if (!probe.is_elf || !probe.is_dynamic) return;
    extern char **environ;
    char *rehearsal_argv[] = { (char *)"true", NULL };
    g_exec_rehearsal_thread = pthread_self();
    __atomic_store_n(&g_exec_rehearsal, 1, __ATOMIC_RELEASE);
    cortex_execve(rehearsal_target, rehearsal_argv, environ, 0);
    __atomic_store_n(&g_exec_rehearsal, 0, __ATOMIC_RELEASE);
}

static void prepare_exec_in_parent(int level) {
    // One thread prepares (two rehearsing at once would take each other for the other's thread).
    // Not waiting for the lock: a signal handler that forks while its thread is preparing would wait
    // for itself; a busy lock leaves the preparation to a later fork().
    if (pthread_mutex_trylock(&g_exec_prepare_lock) != 0) return;
    int done = __atomic_load_n(&g_exec_prepared, __ATOMIC_ACQUIRE);
    if (done >= level) {
        pthread_mutex_unlock(&g_exec_prepare_lock);
        return;
    }
    int saved_errno = errno;
    init_cortex_hook();
    real_execve();
    if (g_cortex_root[0] != '\0') {
        if (done < 1) {
            char ld_so[PATH_MAX];
#if defined(__aarch64__)
            uint16_t machine = 183;
#elif defined(__arm__)
            uint16_t machine = 40;
#elif defined(__x86_64__)
            uint16_t machine = 62;
#else
            uint16_t machine = 0;
#endif
            if (machine && find_dynamic_linker_for_machine(g_cortex_root, machine, ld_so, sizeof(ld_so))) {
                // readlink(), open(), read() and close() behind the hooks, as the probe calls them
                char resolved[PATH_MAX];
                struct exec_probe probe;
                resolve_symlinks(ld_so, resolved, sizeof(resolved), 0);
                probe_exec_file(ld_so, &probe);
            }
            char hook_buf[PATH_MAX];
            cortex_hook_library(hook_buf, sizeof(hook_buf));
            struct stat st;
            probe_fstat(-1, &st); // looks fstat() up; -1 only fails with EBADF
            char conf[PATH_MAX * 2];
            ldconf_dirs(conf, sizeof(conf)); // ld.so.conf read here, so the children only compare times
        }
        if (level >= 2) rehearse_exec();
    }
    __atomic_store_n(&g_exec_prepared, level, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_exec_prepare_lock);
    errno = saved_errno;
}

pid_t fork(void) {
    static pid_t (*orig_fork)(void) = NULL;
    if (!orig_fork) orig_fork = (pid_t (*)(void))dlsym(RTLD_NEXT, "fork");
    if (!orig_fork) {
        errno = ENOSYS;
        return -1;
    }
    hl_ready_for_children();
    int done = __atomic_load_n(&g_exec_prepared, __ATOMIC_ACQUIRE);
    if (done < 2) {
        static int forks = 0;
        int n = __atomic_add_fetch(&forks, 1, __ATOMIC_RELAXED);
        if (n == 1 || n >= CORTEX_FORKS_BEFORE_REHEARSAL) prepare_exec_in_parent(n >= CORTEX_FORKS_BEFORE_REHEARSAL ? 2 : 1);
    }
    pid_t pid = orig_fork();
    // A child forked from a signal handler that interrupted a rehearsal is not rehearsing: its
    // execve() is a real one (only read in the usual case, so no page is copied for it)
    if (pid == 0 && __atomic_load_n(&g_exec_rehearsal, __ATOMIC_RELAXED)) __atomic_store_n(&g_exec_rehearsal, 0, __ATOMIC_RELAXED);
    return pid;
}

extern char **environ;

int execv(const char *path, char *const argv[]) {
    return execve(path, argv, environ);
}

int execl(const char *path, const char *arg0, ...) {
    va_list args;
    va_start(args, arg0);
    int count = (arg0 != NULL) ? 1 : 0;
    if (arg0 != NULL) {
        while (va_arg(args, const char *) != NULL) {
            count++;
        }
    }
    va_end(args);

    char **argv = (char **)calloc(count + 1, sizeof(char *));
    if (!argv) {
        errno = ENOMEM;
        return -1;
    }
    if (count > 0) {
        argv[0] = (char *)arg0;
        va_start(args, arg0);
        for (int i = 1; i < count; i++) {
            argv[i] = va_arg(args, char *);
        }
        va_end(args);
    }
    argv[count] = NULL;
    int ret = execv(path, argv);
    free(argv);
    return ret;
}

int execlp(const char *file, const char *arg0, ...) {
    va_list args;
    va_start(args, arg0);
    int count = (arg0 != NULL) ? 1 : 0;
    if (arg0 != NULL) {
        while (va_arg(args, const char *) != NULL) {
            count++;
        }
    }
    va_end(args);

    char **argv = (char **)calloc(count + 1, sizeof(char *));
    if (!argv) {
        errno = ENOMEM;
        return -1;
    }
    if (count > 0) {
        argv[0] = (char *)arg0;
        va_start(args, arg0);
        for (int i = 1; i < count; i++) {
            argv[i] = va_arg(args, char *);
        }
        va_end(args);
    }
    argv[count] = NULL;
    int ret = execvp(file, argv);
    free(argv);
    return ret;
}

int execle(const char *path, const char *arg0, ...) {
    va_list args;
    va_start(args, arg0);
    int count = (arg0 != NULL) ? 1 : 0;
    if (arg0 != NULL) {
        while (va_arg(args, const char *) != NULL) {
            count++;
        }
    }
    char *const *envp = va_arg(args, char *const *);
    va_end(args);

    char **argv = (char **)calloc(count + 1, sizeof(char *));
    if (!argv) {
        errno = ENOMEM;
        return -1;
    }
    if (count > 0) {
        argv[0] = (char *)arg0;
        va_start(args, arg0);
        for (int i = 1; i < count; i++) {
            argv[i] = va_arg(args, char *);
        }
        va_end(args);
    }
    argv[count] = NULL;
    int ret = execve(path, argv, (char *const *)envp);
    free(argv);
    return ret;
}

// The PATH lookup of execvp(), execvpe() and posix_spawnp(), as glibc does it: an empty entry (a
// leading, trailing or doubled ':') is the current directory, and a file found that is not an
// executable one is passed over for the next directory (it was run, and the call failed with
// EACCES although a later directory had the program). The directories of Ubuntu's own programs
// are searched after PATH, as before, for callers that left them out. `try` runs a candidate and
// returns 1 when the search is over (its result is the call's), 0 to go on with errno set.
typedef int (*cortex_path_try_fn)(const char *candidate, void *ctx);

static int candidate_is_executable(const char *candidate) {
    struct stat st;
    if (stat(candidate, &st) != 0) return -1;             // not there: the next directory
    if (!S_ISREG(st.st_mode) || access(candidate, X_OK) != 0) return 0; // there, but not runnable
    return 1;
}

// child_dir: the directory a relative entry of PATH is looked for in, when it is not this process's (NULL)
static int cortex_search_path(const char *file, const char *path_env, const char *child_dir, cortex_path_try_fn try_fn, void *ctx) {
    if (!path_env) path_env = "/usr/local/bin:/usr/bin:/bin";
    size_t file_len = strlen(file);
    int got_eacces = 0;
    static const char *const standard[] = {"/usr/bin", "/bin", "/usr/sbin", "/sbin", "/usr/local/bin", NULL};
    const char *p = path_env;
    int in_path = 1, si = 0;
    for (;;) {
        const char *dir;
        size_t dir_len;
        if (in_path) {
            const char *end = strchr(p, ':');
            if (!end) end = p + strlen(p);
            dir = p;
            dir_len = (size_t)(end - p);
            if (*end == ':') {
                p = end + 1;
            } else {
                in_path = 0; // the last entry; the standard directories follow
            }
        } else {
            if (!standard[si]) break;
            dir = standard[si++];
            dir_len = strlen(dir);
        }
        char candidate[PATH_MAX];
        if (dir_len == 0) {
            if (file_len + 1 > sizeof(candidate)) continue;
            memcpy(candidate, file, file_len + 1); // the current directory
        } else {
            if (dir_len + 1 + file_len + 1 > sizeof(candidate)) continue;
            memcpy(candidate, dir, dir_len);
            candidate[dir_len] = '/';
            memcpy(candidate + dir_len + 1, file, file_len + 1);
        }
        char in_child_dir[PATH_MAX];
        const char *looked_at = candidate;
        if (child_dir && candidate[0] != '/') {
            int n = snprintf(in_child_dir, sizeof(in_child_dir), "%s/%s", child_dir, candidate);
            if (n < 0 || (size_t)n >= sizeof(in_child_dir)) continue;
            looked_at = in_child_dir;
        }
        int runnable = candidate_is_executable(looked_at);
        if (runnable < 0) continue;
        if (runnable == 0) {
            got_eacces = 1;
            continue;
        }
        if (try_fn(candidate, ctx)) return 1;
        if (errno == EACCES) got_eacces = 1;
        else if (errno != ENOENT && errno != ENOTDIR && errno != ESTALE && errno != ENODEV && errno != ETIMEDOUT) return 0;
    }
    errno = got_eacces ? EACCES : ENOENT;
    return 0;
}

struct cortex_execvp_ctx {
    char *const *argv;
    char *const *envp;
};

// A file the kernel does not know how to run (a script without "#!") is run by /bin/sh, as glibc's
// execvp() does it: "#!"-less shell scripts in PATH (configure helpers, old tools) failed with
// ENOEXEC. Returns only when /bin/sh could not be run either.
static void exec_as_script(const char *path, char *const argv[], char *const envp[]) {
    int argc = 0;
    while (argv && argv[argc]) argc++;
    char **sh_argv = (char **)calloc((size_t)argc + 2, sizeof(char *));
    if (!sh_argv) {
        errno = ENOMEM;
        return;
    }
    sh_argv[0] = (char *)"/bin/sh";
    sh_argv[1] = (char *)path;
    for (int i = 1; i < argc; i++) sh_argv[i + 1] = argv[i];
    execve("/bin/sh", sh_argv, envp);
    int saved = errno;
    free(sh_argv);
    errno = saved;
}

static int execvp_try(const char *candidate, void *opaque) {
    struct cortex_execvp_ctx *ctx = (struct cortex_execvp_ctx *)opaque;
    execve(candidate, ctx->argv, ctx->envp);
    if (errno != ENOEXEC) return 0;
    exec_as_script(candidate, ctx->argv, ctx->envp);
    return 1; // the shell could not be run: that is the answer, not another directory
}

static const char *path_of_env(char *const envp[]) {
    if (envp) {
        for (char *const *ep = envp; *ep; ep++) {
            if (strncmp(*ep, "PATH=", 5) == 0) return *ep + 5;
        }
    }
    return getenv("PATH");
}

int execvpe(const char *file, char *const argv[], char *const envp[]) {
    if (!file || !*file) {
        errno = ENOENT;
        return -1;
    }
    if (strchr(file, '/')) {
        execve(file, argv, envp);
        if (errno == ENOEXEC) exec_as_script(file, argv, envp);
        return -1;
    }
    struct cortex_execvp_ctx ctx = {argv, envp};
    cortex_search_path(file, path_of_env(envp), NULL, execvp_try, &ctx);
    return -1;
}

int execvp(const char *file, char *const argv[]) {
    return execvpe(file, argv, environ);
}

typedef int (*orig_posix_spawn_f_type)(pid_t *, const char *, const posix_spawn_file_actions_t *,
                                      const posix_spawnattr_t *, char *const [], char *const []);

// Set in a thread while it is in pidfd_spawn() or pidfd_spawnp(), which are posix_spawn() except that they
// give a descriptor of the child's process in place of its number.
static __thread int g_spawn_gives_pidfd;

static orig_posix_spawn_f_type real_posix_spawn(void) {
    if (g_spawn_gives_pidfd) {
        static orig_posix_spawn_f_type orig_pidfd_spawn = NULL; // int * is what pid_t * is, too
        if (!orig_pidfd_spawn) orig_pidfd_spawn = (orig_posix_spawn_f_type)dlsym(RTLD_NEXT, "pidfd_spawn");
        return orig_pidfd_spawn;
    }
    static orig_posix_spawn_f_type orig_posix_spawn = NULL;
    if (!orig_posix_spawn) orig_posix_spawn = (orig_posix_spawn_f_type)dlsym(RTLD_NEXT, "posix_spawn");
    return orig_posix_spawn;
}

// What posix_spawn() or pidfd_spawn() returns for a child that was started with fork()
static int spawned_by_fork(pid_t *pid, pid_t child) {
    int result = child;
    if (g_spawn_gives_pidfd) {
#ifdef SYS_pidfd_open
        result = (int)syscall(SYS_pidfd_open, child, 0);
#else
        result = -1;
#endif
        if (result < 0) {
            while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
            return ENOSYS;
        }
    }
    if (pid) *pid = result;
    return 0;
}

static int cortex_posix_spawn(pid_t *pid, const char *path,
                              const posix_spawn_file_actions_t *file_actions,
                              const posix_spawnattr_t *attrp,
                              char *const argv[], char *const envp[], int depth);

static int run_posix_spawn(orig_posix_spawn_f_type f, pid_t *pid, const char *path,
                           const posix_spawn_file_actions_t *file_actions,
                           const posix_spawnattr_t *attrp,
                           char *const argv[], char *const envp[], int use_runner) {
    if (in_exec_rehearsal()) {
        if (pid) *pid = 0;
        return 0;
    }
    if (!f) return ENOSYS;
    if (use_runner && is_in_cortex_root(path)) {
        const char *runner = cortex_exec_runner();
        if (runner) {
            int r;
            if (argv && argv[0] && strcmp(argv[0], path) == 0) {
                r = f(pid, runner, file_actions, attrp, argv, envp);
            } else {
                char **bin_env = env_with_exec_bin(envp, path);
                if (bin_env) {
                    r = f(pid, runner, file_actions, attrp, argv, bin_env);
                    free_exec_bin_env(bin_env);
                } else {
                    r = ENOMEM;
                }
            }
            if (r == 0 || (r != ENOENT && r != EACCES)) return r;
        }
    }
    return f(pid, path, file_actions, attrp, argv, envp);
}

// A rootfs script: start its interpreter with the same file actions and attributes. Handing the
// script to the kernel resolves "#!/bin/sh" to Android's own shell, which crashed on the glibc
// hook in LD_PRELOAD (and "#!/usr/bin/env" etc. used to fall back to fork() + execve(), which
// dropped the file actions).
static int spawn_script(pid_t *pid, const char *caller_path, const char *target, struct exec_probe *probe,
                        const posix_spawn_file_actions_t *file_actions, const posix_spawnattr_t *attrp,
                        char *const argv[], char *const envp[], int depth) {
    char *interp;
    char *interp_arg;
    parse_shebang(probe->hdr, &interp, &interp_arg);
    char interp_buf[PATH_MAX];
    const char *rewritten_interp = shebang_interpreter(interp, interp_buf, sizeof(interp_buf));
    const char *script = script_arg_path(caller_path, target, rewritten_interp);
    char **new_argv = build_script_argv(strip_cortex_root(rewritten_interp), interp_arg, script, argv);
    if (!new_argv) return ENOMEM;
    int ret;
    if (is_host_interpreter(rewritten_interp)) {
        orig_posix_spawn_f_type orig_posix_spawn = real_posix_spawn();
        char **sys_env = clean_env_for_system(envp);
        ret = orig_posix_spawn ? orig_posix_spawn(pid, rewritten_interp, file_actions, attrp, new_argv, sys_env) : ENOSYS;
        free_modified_env(sys_env, envp);
    } else {
        ret = cortex_posix_spawn(pid, rewritten_interp, file_actions, attrp, new_argv, envp, depth + 1);
    }
    free(new_argv);
    return ret;
}

static int cortex_posix_spawn(pid_t *pid, const char *path,
                              const posix_spawn_file_actions_t *file_actions,
                              const posix_spawnattr_t *attrp,
                              char *const argv[], char *const envp[], int depth) {
    orig_posix_spawn_f_type orig_posix_spawn = real_posix_spawn();

    const char *caller_path = path;
    char abs_buf[PATH_MAX];
    char dir[PATH_MAX];
    // The child looks for the program after the file actions, in the directory they changed to
    path = path && path[0] != '\0' && path[0] != '/' && spawn_actions_dir(file_actions, dir, sizeof(dir))
               ? absolutize_exec_path_in(dir, path, abs_buf, sizeof(abs_buf))
               : absolutize_exec_path(path, abs_buf, sizeof(abs_buf));

    init_cortex_hook();
    hl_ready_for_children();
    char program_buf[PATH_MAX];
    const char *program = program_of_proc_exe(path, program_buf, sizeof(program_buf));
    if (program) path = caller_path = program;
    char wrapper_buf[64];
    const char *wrapper = privileged_wrapper(path, wrapper_buf, sizeof(wrapper_buf));
    if (wrapper) path = caller_path = wrapper;

    char buf[PATH_MAX];
    const char *target = hl_to_exec(rewrite_path(path, buf, sizeof(buf)), buf);

    const char *f_base = (path != NULL) ? strrchr(path, '/') : NULL;
    f_base = (f_base != NULL) ? f_base + 1 : (path != NULL ? path : "");

    const char *prog_name = exec_prog_name(target);

    if (strcmp(f_base, "ldconfig") == 0 ||
        strcmp(f_base, "ldconfig.real") == 0 ||
        strcmp(f_base, "systemd-machine-id-setup") == 0 ||
        strcmp(f_base, "systemd-tmpfiles") == 0 ||
        strcmp(f_base, "start-stop-daemon") == 0 ||
        strcmp(prog_name, "ldconfig") == 0 ||
        strcmp(prog_name, "ldconfig.real") == 0 ||
        strcmp(prog_name, "systemd-machine-id-setup") == 0 ||
        strcmp(prog_name, "systemd-tmpfiles") == 0 ||
        strcmp(prog_name, "start-stop-daemon") == 0) {
        if ((is_ldconfig_name(f_base) || is_ldconfig_name(prog_name)) && ldconfig_wants_list(argv) && depth == 0) {
            // Its output goes where the file actions say: a shell is started with them, whose exec
            // of ldconfig prints the list
            size_t argc = 0;
            while (argv[argc]) argc++;
            char **shell_argv = (char **)calloc(argc + 4, sizeof(char *));
            if (!shell_argv) return ENOMEM;
            shell_argv[0] = (char *)"sh";
            shell_argv[1] = (char *)"-c";
            shell_argv[2] = (char *)"exec /usr/sbin/ldconfig \"$@\"";
            for (size_t i = 0; i < argc; i++) shell_argv[3 + i] = argv[i];
            int ret = cortex_posix_spawn(pid, "/bin/sh", file_actions, attrp, shell_argv, envp, 1);
            free(shell_argv);
            return ret;
        }
        pid_t child = fork();
        if (child == 0) {
            if (is_ldconfig_name(f_base) || is_ldconfig_name(prog_name)) ldconfig_mark_cache();
            _exit(0);
        } else if (child > 0) {
            return spawned_by_fork(pid, child);
        }
        return errno;
    }
    if (strcmp(f_base, "mountpoint") == 0 || strcmp(prog_name, "mountpoint") == 0) {
        int is_virtual_fs = 0;
        for (int i = 1; argv && argv[i]; i++) {
            if (strcmp(argv[i], "/proc") == 0 || strcmp(argv[i], "/proc/") == 0 ||
                strcmp(argv[i], "/sys") == 0 || strcmp(argv[i], "/sys/") == 0 ||
                strcmp(argv[i], "/dev") == 0 || strcmp(argv[i], "/dev/") == 0 ||
                strcmp(argv[i], "/dev/pts") == 0) {
                is_virtual_fs = 1;
                break;
            }
        }
        if (is_virtual_fs) {
            pid_t child = fork();
            if (child == 0) {
                _exit(0);
            } else if (child > 0) {
                return spawned_by_fork(pid, child);
            }
            return errno;
        }
    }
    if (strcmp(f_base, "policy-rc.d") == 0 || strcmp(prog_name, "policy-rc.d") == 0) {
        pid_t child = fork();
        if (child == 0) {
            _exit(101);
        } else if (child > 0) {
            return spawned_by_fork(pid, child);
        }
        return errno;
    }

    char *const *orig_ep = envp ? envp : environ;
    int in_root = g_cortex_root[0] != '\0' && strncmp(target, g_cortex_root, g_cortex_root_len) == 0;

    struct exec_probe probe;
    char resolved_target[PATH_MAX];
    const char *elf_target = target;
    if (in_root) {
        elf_target = select_exec_target(target, resolved_target, sizeof(resolved_target), &probe);
        if (!probe.is_elf && probe.n >= 2 && probe.hdr[0] == '#' && probe.hdr[1] == '!') {
            // Like the kernel, give up after a few nested "#!" interpreters.
            if (depth >= CORTEX_MAX_SHEBANG_DEPTH) return ELOOP;
            return spawn_script(pid, caller_path, target, &probe, file_actions, attrp, argv, orig_ep, depth);
        }
        if (exec_format_unknown(elf_target, &probe)) return ENOEXEC; // posix_spawn()'s answer for it (#117)
    } else {
        probe.hdr[0] = '\0';
        probe.n = -1;
        probe.is_elf = 0;
        probe.is_dynamic = 0;
        probe.android_interp = 0;
        probe.e_machine = 0;
        probe.mode = 0;
        probe.runpath[0] = '\0';
        probe.runpath_is_rpath = 0;
    }

    char ld_so[PATH_MAX];
    ld_so[0] = '\0';
    int has_ld_so = probe.is_dynamic ? find_dynamic_linker_for_machine(g_cortex_root, probe.e_machine, ld_so, sizeof(ld_so)) : 0;

    // Android programs get Android's environment, as execve() gives them: the glibc hook in
    // LD_PRELOAD crashes them.
    char **new_envp = in_root ? ensure_hook_in_envp(orig_ep, elf_target) : clean_env_for_system(orig_ep);

    int ret = -1;
    if (has_ld_so && strcmp(elf_target, ld_so) != 0) {
        ensure_exec_bit(elf_target, probe.mode);
        if (probe.e_machine == 183) prepare_static_program_ex(elf_target, 1); // a Go program: for Android (#42), with cgo (#101)

        char hook_buf[PATH_MAX];
        const char *hook_so = cortex_hook_library(hook_buf, sizeof(hook_buf));
        char ld_lib_path[PATH_MAX * 6];
        build_ld_library_path(orig_ep, probe.runpath, probe.runpath_is_rpath, elf_target, ld_lib_path, sizeof(ld_lib_path));
        char **new_argv = build_ldso_argv(ld_so, hook_so, ld_lib_path, elf_target, prog_name, argv);
        if (new_argv) {
            ret = run_posix_spawn(orig_posix_spawn, pid, ld_so, file_actions, attrp, new_argv, new_envp, 1);
            if (ret == EACCES && chmod(ld_so, 0755) == 0) {
                // ld.so without its exec bit (an unusual restore): fix it once and retry
                ret = run_posix_spawn(orig_posix_spawn, pid, ld_so, file_actions, attrp, new_argv, new_envp, 1);
            }
            free(new_argv);
        }
    } else {
        const char *exec_path = target;
        int is_static_elf = (in_root && probe.is_elf && !probe.is_dynamic);
        if (is_static_elf) {
            prepare_static_program(elf_target);
            exec_path = elf_target;
        }
        char *relinterp_added = NULL;
        char **relinterp_env = is_static_elf ? env_for_relinterp(elf_target, new_envp, &relinterp_added) : NULL;
        ret = run_posix_spawn(orig_posix_spawn, pid, exec_path, file_actions, attrp, argv, relinterp_env ? relinterp_env : new_envp, is_static_elf);
        free(relinterp_env);
        free(relinterp_added);
    }

    // posix_spawn()'s own errors are the caller's (ENOENT, EACCES, ENOEXEC...): they are returned. Only
    // a C library that cannot spawn here at all (ENOSYS) is helped with fork() and execve(), and only
    // without file actions and attributes, which that cannot apply; the child's exec error comes back
    // through a pipe. Before, every failure became a child that exited with 127 and a success: the
    // redirections were lost, and Python's subprocess raised nothing for a program that did not exist.
    if (ret == ENOSYS && !file_actions && !attrp) {
        int errpipe[2];
        if (pipe2(errpipe, O_CLOEXEC) != 0) {
            free_modified_env(new_envp, orig_ep);
            return ret;
        }
        pid_t child = fork();
        if (child < 0) {
            int e = errno;
            close(errpipe[0]);
            close(errpipe[1]);
            free_modified_env(new_envp, orig_ep);
            return e;
        } else if (child == 0) {
            close(errpipe[0]);
            execve(target, argv, new_envp);
            int e = errno;
            ssize_t w = write(errpipe[1], &e, sizeof(e));
            (void)w;
            _exit(127);
        }
        close(errpipe[1]);
        int child_err = 0;
        ssize_t r;
        do {
            r = read(errpipe[0], &child_err, sizeof(child_err));
        } while (r < 0 && errno == EINTR);
        close(errpipe[0]);
        free_modified_env(new_envp, orig_ep);
        if (r == (ssize_t)sizeof(child_err)) {
            int st;
            while (waitpid(child, &st, 0) < 0 && errno == EINTR) {}
            return child_err ? child_err : ENOEXEC;
        }
        return spawned_by_fork(pid, child);
    }
    free_modified_env(new_envp, orig_ep);
    return ret;
}

int posix_spawn(pid_t *pid, const char *path,
                const posix_spawn_file_actions_t *file_actions,
                const posix_spawnattr_t *attrp,
                char *const argv[], char *const envp[]) {
    posix_spawnattr_t sanitized;
    return cortex_posix_spawn(pid, path, file_actions, spawn_attr_for_android(attrp, &sanitized), argv, envp, 0);
}

struct cortex_spawnp_ctx {
    pid_t *pid;
    const posix_spawn_file_actions_t *file_actions;
    const posix_spawnattr_t *attrp;
    char *const *argv;
    char *const *envp;
    int ret;
};

static int spawnp_try(const char *candidate, void *opaque) {
    struct cortex_spawnp_ctx *ctx = (struct cortex_spawnp_ctx *)opaque;
    ctx->ret = posix_spawn(ctx->pid, candidate, ctx->file_actions, ctx->attrp, ctx->argv, ctx->envp);
    if (ctx->ret == ENOEXEC) {
        // a file the kernel cannot run (a script without "#!"): posix_spawnp() runs it with /bin/sh, as glibc does
        int argc = 0;
        while (ctx->argv && ctx->argv[argc]) argc++;
        char **sh_argv = (char **)calloc((size_t)argc + 2, sizeof(char *));
        if (sh_argv) {
            sh_argv[0] = (char *)"/bin/sh";
            sh_argv[1] = (char *)candidate;
            for (int i = 1; i < argc; i++) sh_argv[i + 1] = ctx->argv[i];
            ctx->ret = posix_spawn(ctx->pid, "/bin/sh", ctx->file_actions, ctx->attrp, sh_argv, ctx->envp);
            free(sh_argv);
        }
    }
    if (ctx->ret == 0) return 1;
    errno = ctx->ret;
    return 0;
}

int posix_spawnp(pid_t *pid, const char *file,
                 const posix_spawn_file_actions_t *file_actions,
                 const posix_spawnattr_t *attrp,
                 char *const argv[], char *const envp[]) {
    if (!file || !*file) {
        return ENOENT;
    }
    if (strchr(file, '/')) {
        return posix_spawn(pid, file, file_actions, attrp, argv, envp);
    }
    int saved_errno = errno;
    struct cortex_spawnp_ctx ctx = {pid, file_actions, attrp, argv, envp, 0};
    char dir[PATH_MAX];
    const char *child_dir = spawn_actions_dir(file_actions, dir, sizeof(dir)) ? dir : NULL;
    int found = cortex_search_path(file, path_of_env(envp), child_dir, spawnp_try, &ctx);
    int ret = found ? ctx.ret : errno;
    errno = saved_errno;
    // Nothing found: ENOENT without starting a child that could only fail
    return ret;
}

int pidfd_spawn(int *__restrict pidfd, const char *__restrict path,
                const posix_spawn_file_actions_t *__restrict file_actions,
                const posix_spawnattr_t *__restrict attrp,
                char *const argv[], char *const envp[]) {
    int outer = g_spawn_gives_pidfd;
    g_spawn_gives_pidfd = 1;
    int ret = posix_spawn(pidfd, path, file_actions, attrp, argv, envp);
    g_spawn_gives_pidfd = outer;
    return ret;
}

int pidfd_spawnp(int *__restrict pidfd, const char *__restrict file,
                 const posix_spawn_file_actions_t *__restrict file_actions,
                 const posix_spawnattr_t *__restrict attrp,
                 char *const argv[], char *const envp[]) {
    int outer = g_spawn_gives_pidfd;
    g_spawn_gives_pidfd = 1;
    int ret = posix_spawnp(pidfd, file, file_actions, attrp, argv, envp);
    g_spawn_gives_pidfd = outer;
    return ret;
}

// ---- system(), popen() and pclose() ---------------------------------------------------------
// glibc starts the shell of system() and popen() from inside the C library (its own posix_spawn and
// execve), where the hook's execve() is not called: the kernel ran the machine's /bin/sh, which on
// Android is the system's own shell, and that one failed to link against Ubuntu's libraries
// ("CANNOT LINK EXECUTABLE sh: ...libc.so has bad ELF magic", #49). They start Ubuntu's /bin/sh here.

extern char **environ;

static pid_t start_shell(const char *command, int child_fd, int target_fd, const sigset_t *mask,
                         const struct sigaction *intr, const struct sigaction *quit, int close_popen_streams);

// While system() waits, SIGINT and SIGQUIT are ignored; with several threads in system() at once, the
// first one in saves the dispositions and the last one out puts them back (as glibc does)
static pthread_mutex_t g_system_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_system_waiting;
static struct sigaction g_system_intr, g_system_quit;

// system(3) as POSIX describes it: SIGINT and SIGQUIT ignored and SIGCHLD blocked while it waits
int system(const char *command) {
    if (!command) return access("/bin/sh", X_OK) == 0; // whether there is a shell (Ubuntu's)
    pthread_mutex_lock(&g_system_lock);
    if (g_system_waiting++ == 0) {
        struct sigaction ignore;
        memset(&ignore, 0, sizeof(ignore));
        ignore.sa_handler = SIG_IGN;
        sigemptyset(&ignore.sa_mask);
        sigaction(SIGINT, &ignore, &g_system_intr);
        sigaction(SIGQUIT, &ignore, &g_system_quit);
    }
    struct sigaction intr = g_system_intr, quit = g_system_quit;
    pthread_mutex_unlock(&g_system_lock);
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &old);

    int status = -1;
    pid_t pid = start_shell(command, -1, -1, &old, &intr, &quit, 0);
    if (pid > 0) {
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) {
                status = -1;
                break;
            }
        }
    }
    int saved = errno;
    pthread_mutex_lock(&g_system_lock);
    if (--g_system_waiting == 0) {
        sigaction(SIGINT, &g_system_intr, NULL);
        sigaction(SIGQUIT, &g_system_quit, NULL);
    }
    pthread_mutex_unlock(&g_system_lock);
    sigprocmask(SIG_SETMASK, &old, NULL);
    errno = saved;
    return status;
}

// The streams popen() made, with their shells: pclose() waits for the one of its stream
struct cortex_popen {
    FILE *fp;
    pid_t pid;
    struct cortex_popen *next;
};
static struct cortex_popen *g_popen_streams;
static pthread_mutex_t g_popen_lock = PTHREAD_MUTEX_INITIALIZER;

static pid_t start_shell(const char *command, int child_fd, int target_fd, const sigset_t *mask,
                         const struct sigaction *intr, const struct sigaction *quit, int close_popen_streams) {
    pid_t pid = fork();
    if (pid != 0) return pid;
    if (intr) sigaction(SIGINT, intr, NULL);
    if (quit) sigaction(SIGQUIT, quit, NULL);
    if (mask) sigprocmask(SIG_SETMASK, mask, NULL);
    if (child_fd >= 0) {
        if (child_fd == target_fd) {
            fcntl(target_fd, F_SETFD, 0);
        } else if (dup2(child_fd, target_fd) < 0) {
            _exit(127);
        }
    }
    // POSIX: the streams of earlier popen() calls are not open in the new shell
    if (close_popen_streams) {
        for (struct cortex_popen *p = g_popen_streams; p; p = p->next) {
            int fd = fileno(p->fp);
            if (fd >= 0 && fd != target_fd) close(fd);
        }
    }
    char *const argv[] = { (char *)"sh", (char *)"-c", (char *)command, NULL };
    cortex_execve("/bin/sh", argv, environ, 0);
    _exit(127);
}

FILE *popen(const char *command, const char *type) {
    if (!command || !type || (type[0] != 'r' && type[0] != 'w')) {
        errno = EINVAL;
        return NULL;
    }
    int reading = type[0] == 'r';
    int keep_on_exec = strchr(type, 'e') == NULL;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) return NULL;
    int parent_end = reading ? fds[0] : fds[1];
    int child_end = reading ? fds[1] : fds[0];
    struct cortex_popen *entry = (struct cortex_popen *)malloc(sizeof(*entry));
    if (!entry) {
        close(fds[0]);
        close(fds[1]);
        errno = ENOMEM;
        return NULL;
    }
    pthread_mutex_lock(&g_popen_lock);
    pid_t pid = start_shell(command, child_end, reading ? STDOUT_FILENO : STDIN_FILENO, NULL, NULL, NULL, 1);
    int saved = errno;
    close(child_end);
    FILE *fp = NULL;
    if (pid > 0) {
        if (keep_on_exec) fcntl(parent_end, F_SETFD, 0);
        fp = fdopen(parent_end, reading ? "r" : "w");
        saved = errno;
    }
    if (!fp) {
        close(parent_end);
        pthread_mutex_unlock(&g_popen_lock);
        free(entry);
        if (pid > 0) {
            // A shell nobody will read or write: it is not left to run (or waited for while it does)
            kill(pid, SIGKILL);
            while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        }
        errno = saved;
        return NULL;
    }
    entry->fp = fp;
    entry->pid = pid;
    entry->next = g_popen_streams;
    g_popen_streams = entry;
    pthread_mutex_unlock(&g_popen_lock);
    return fp;
}

int pclose(FILE *stream) {
    struct cortex_popen *found = NULL;
    pthread_mutex_lock(&g_popen_lock);
    for (struct cortex_popen **p = &g_popen_streams; *p; p = &(*p)->next) {
        if ((*p)->fp == stream) {
            found = *p;
            *p = found->next;
            break;
        }
    }
    // Closed before the lock is let go: a popen() in between would fork a shell that keeps this pipe open,
    // and the shell of this stream would wait for its end of it
    if (found) fclose(stream);
    pthread_mutex_unlock(&g_popen_lock);
    if (!found) {
        // Not one of ours: glibc's own
        static int (*orig_pclose)(FILE *) = NULL;
        if (!orig_pclose) orig_pclose = (int (*)(FILE *))dlsym(RTLD_NEXT, "pclose");
        if (!orig_pclose) {
            errno = ECHILD;
            return -1;
        }
        return orig_pclose(stream);
    }
    pid_t pid = found->pid;
    free(found);
    int status = -1;
    pid_t r;
    do {
        r = waitpid(pid, &status, 0);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? -1 : status;
}

#endif /* !CORTEX_HOST_TEST */
