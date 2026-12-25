// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// What execve() and posix_spawn() need to know about a program: its ld.so, whether it is a
// dynamic ELF, a script and its interpreter, and the argument lists built from that.

// Relative exec paths ("./configure", "bin/tool", "../x.sh") must go through the same
// CORTEX_ROOT routing as absolute ones. Without this they were mistaken for Android host
// binaries and handed to the kernel unchanged, which then resolved "#!/bin/bash" (or a glibc
// PT_INTERP) literally and failed with "bad interpreter: No such file or directory".
// getcwd() is not virtualised, so cwd + path is a real path that starts with CORTEX_ROOT.
// cwd: the directory path is looked for in (its content is changed).
static const char *absolutize_exec_path_in(char *cwd, const char *path, char *buffer, size_t bufsize) {
    while (path[0] == '.' && path[1] == '/') {
        path += 2;
        while (path[0] == '/') path++;
    }
    if (path[0] == '\0' || strcmp(path, ".") == 0) return path;

    size_t cwd_len = strlen(cwd);
    while (cwd_len > 1 && cwd[cwd_len - 1] == '/') cwd[--cwd_len] = '\0';
    int n = snprintf(buffer, bufsize, "%s%s%s", cwd, (cwd_len == 1 && cwd[0] == '/') ? "" : "/", path);
    if (n < 0 || (size_t)n >= bufsize) return path;
    return buffer;
}

static const char *absolutize_exec_path(const char *path, char *buffer, size_t bufsize) {
    if (!path || path[0] == '\0' || path[0] == '/') return path;
    char cwd[PATH_MAX];
    static char *(*real_getcwd)(char *, size_t) = NULL;
    if (!real_getcwd) real_getcwd = (char *(*)(char *, size_t))dlsym(RTLD_NEXT, "getcwd");
    if (!real_getcwd || !real_getcwd(cwd, sizeof(cwd))) return path;
    return absolutize_exec_path_in(cwd, path, buffer, bufsize);
}

static char s_cached_ld_so[PATH_MAX] = {0};
static char s_cached_ld_root[PATH_MAX] = {0};
static uint16_t s_cached_e_machine = 0;

// ld.so inside `cortex_root` for an ELF with machine type `e_machine` (0 when unknown).
static int find_dynamic_linker_for_machine(const char *cortex_root, uint16_t e_machine, char *out_ld_so, size_t max_len) {
    if (!cortex_root || cortex_root[0] == '\0' || !out_ld_so || max_len == 0) return 0;

    if (s_cached_ld_so[0] != '\0' && strcmp(s_cached_ld_root, cortex_root) == 0 &&
        e_machine != 0 && e_machine == s_cached_e_machine) {
        cortex_copy_cstr(out_ld_so, max_len, s_cached_ld_so);
        return 1;
    }

    const char *aarch64_cands[] = {
        "/usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1",
        "/usr/lib/aarch64-linux-gnu/ld-2.43.so",
        "/usr/lib/aarch64-linux-gnu/ld-2.39.so",
        "/lib/ld-linux-aarch64.so.1",
        "/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1",
        "/usr/lib/ld-linux-aarch64.so.1",
        "/usr/lib64/ld-linux-aarch64.so.1",
        "/lib64/ld-linux-aarch64.so.1",
        "/lib/aarch64-linux-gnu/ld-2.43.so",
        "/lib/aarch64-linux-gnu/ld-2.39.so",
        NULL
    };

    const char *armhf_cands[] = {
        "/usr/lib/arm-linux-gnueabihf/ld-linux-armhf.so.3",
        "/usr/lib/arm-linux-gnueabihf/ld-2.43.so",
        "/usr/lib/arm-linux-gnueabihf/ld-2.39.so",
        "/lib/ld-linux-armhf.so.3",
        "/lib/arm-linux-gnueabihf/ld-linux-armhf.so.3",
        "/usr/lib/ld-linux-armhf.so.3",
        "/lib/arm-linux-gnueabihf/ld-2.43.so",
        "/lib/arm-linux-gnueabihf/ld-2.39.so",
        "/usr/lib/arm-linux-gnueabi/ld-linux.so.3",
        "/lib/arm-linux-gnueabi/ld-linux.so.3",
        NULL
    };

    const char *x86_64_cands[] = {
        "/lib64/ld-linux-x86-64.so.2",
        "/usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2",
        "/usr/lib/x86_64-linux-gnu/ld-2.43.so",
        "/usr/lib/x86_64-linux-gnu/ld-2.39.so",
        "/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2",
        NULL
    };

    const char **primary = NULL;
    const char **secondary = NULL;

    if (e_machine == 183) { // EM_AARCH64
        primary = aarch64_cands;
        secondary = NULL;
    } else if (e_machine == 40) { // EM_ARM
        primary = armhf_cands;
        secondary = NULL;
    } else if (e_machine == 62) { // EM_X86_64
        primary = x86_64_cands;
        secondary = NULL;
    } else if (e_machine == 3) { // EM_386
        primary = NULL;
        secondary = NULL;
    } else {
        #if defined(__aarch64__)
        primary = aarch64_cands;
        secondary = armhf_cands;
        #elif defined(__arm__)
        primary = armhf_cands;
        secondary = aarch64_cands;
        #else
        primary = x86_64_cands;
        #endif
    }

    if (primary) {
        for (int i = 0; primary[i] != NULL; i++) {
            snprintf(out_ld_so, max_len, "%s%s", cortex_root, primary[i]);
            if (access(out_ld_so, F_OK) == 0) {
                if (e_machine != 0) {
                    cortex_copy_cstr(s_cached_ld_so, sizeof(s_cached_ld_so), out_ld_so);
                    cortex_copy_cstr(s_cached_ld_root, sizeof(s_cached_ld_root), cortex_root);
                    s_cached_e_machine = e_machine;
                }
                return 1;
            }
        }
    }
    if (secondary) {
        for (int i = 0; secondary[i] != NULL; i++) {
            snprintf(out_ld_so, max_len, "%s%s", cortex_root, secondary[i]);
            if (access(out_ld_so, F_OK) == 0) {
                if (e_machine != 0) {
                    cortex_copy_cstr(s_cached_ld_so, sizeof(s_cached_ld_so), out_ld_so);
                    cortex_copy_cstr(s_cached_ld_root, sizeof(s_cached_ld_root), cortex_root);
                    s_cached_e_machine = e_machine;
                }
                return 1;
            }
        }
    }

    return 0;
}

#ifdef CORTEX_HOST_TEST
// Test entry point taking a program instead of its machine type (cortex-pty.c, which the tests
// include too, has a find_dynamic_linker of its own).
static int hook_find_dynamic_linker(const char *cortex_root, const char *cmd, char *out_ld_so, size_t max_len) {
    if (!cortex_root || cortex_root[0] == '\0' || !out_ld_so || max_len == 0) return 0;

    uint16_t e_machine = 0;
    if (cmd && cmd[0] != '\0') {
        int fd = open(cmd, O_RDONLY);
        if (fd >= 0) {
            unsigned char ehdr[20];
            ssize_t n = read(fd, ehdr, sizeof(ehdr));
            close(fd);
            if (n >= 20 && ehdr[0] == 0x7f && ehdr[1] == 'E' && ehdr[2] == 'L' && ehdr[3] == 'F') {
                e_machine = (uint16_t)(ehdr[18] | (ehdr[19] << 8));
            }
        }
    }
    return find_dynamic_linker_for_machine(cortex_root, e_machine, out_ld_so, max_len);
}
#endif

static int check_elf_dynamic(int fd, const unsigned char *ehdr, ssize_t n) {
    if (n < 52 || ehdr[0] != 0x7f || ehdr[1] != 'E' || ehdr[2] != 'L' || ehdr[3] != 'F') {
        return 0;
    }
    if ((ehdr[4] != 1 && ehdr[4] != 2) || ehdr[5] != 1 /* ELFDATA2LSB */) {
        return 0;
    }
    int is_64 = (ehdr[4] == 2);
    uint64_t phoff = 0;
    uint16_t phentsize = 0;
    uint16_t phnum = 0;
    if (is_64) {
        if (n < 64) return 0;
        memcpy(&phoff, ehdr + 32, sizeof(uint64_t));
        memcpy(&phentsize, ehdr + 54, sizeof(uint16_t));
        memcpy(&phnum, ehdr + 56, sizeof(uint16_t));
    } else {
        uint32_t phoff32 = 0;
        memcpy(&phoff32, ehdr + 28, sizeof(uint32_t));
        phoff = phoff32;
        memcpy(&phentsize, ehdr + 42, sizeof(uint16_t));
        memcpy(&phnum, ehdr + 44, sizeof(uint16_t));
    }
    uint16_t min_phentsize = is_64 ? 56 : 32;
    if (phoff == 0 || phentsize < min_phentsize || phentsize > 4096 || phnum == 0) {
        return 0;
    }
    if ((off_t)phoff < 0 || (uint64_t)(off_t)phoff != phoff) {
        return 0;
    }
    if (lseek(fd, (off_t)phoff, SEEK_SET) < 0) {
        return 0;
    }
    for (int i = 0; i < phnum && i < 128; i++) {
        uint32_t p_type = 0;
        if (read(fd, &p_type, sizeof(p_type)) != sizeof(p_type)) break;
        if (p_type == 3 /* PT_INTERP */) {
            return 1;
        }
        if (lseek(fd, (off_t)(phentsize - sizeof(p_type)), SEEK_CUR) < 0) break;
    }
    return 0;
}

// check_elf_dynamic() on the bytes already read: 1 or 0, or -1 when a program header lies past
// the buffer and the file has to be read after all. Program headers normally follow the ELF
// header directly, so this saves the lseek()/read() pairs.
static int elf_interp_in_buffer(const unsigned char *ehdr, ssize_t n) {
    if (n < 52 || ehdr[0] != 0x7f || ehdr[1] != 'E' || ehdr[2] != 'L' || ehdr[3] != 'F') {
        return 0;
    }
    if ((ehdr[4] != 1 && ehdr[4] != 2) || ehdr[5] != 1 /* ELFDATA2LSB */) {
        return 0;
    }
    int is_64 = (ehdr[4] == 2);
    uint64_t phoff = 0;
    uint16_t phentsize = 0;
    uint16_t phnum = 0;
    if (is_64) {
        if (n < 64) return 0;
        memcpy(&phoff, ehdr + 32, sizeof(uint64_t));
        memcpy(&phentsize, ehdr + 54, sizeof(uint16_t));
        memcpy(&phnum, ehdr + 56, sizeof(uint16_t));
    } else {
        uint32_t phoff32 = 0;
        memcpy(&phoff32, ehdr + 28, sizeof(uint32_t));
        phoff = phoff32;
        memcpy(&phentsize, ehdr + 42, sizeof(uint16_t));
        memcpy(&phnum, ehdr + 44, sizeof(uint16_t));
    }
    uint16_t min_phentsize = is_64 ? 56 : 32;
    if (phoff == 0 || phentsize < min_phentsize || phentsize > 4096 || phnum == 0) {
        return 0;
    }
    if ((off_t)phoff < 0 || (uint64_t)(off_t)phoff != phoff) {
        return 0;
    }
    for (int i = 0; i < phnum && i < 128; i++) {
        uint64_t off = phoff + (uint64_t)i * phentsize;
        if (off > (uint64_t)n || (uint64_t)n - off < sizeof(uint32_t)) return -1;
        uint32_t p_type = 0;
        memcpy(&p_type, ehdr + off, sizeof(p_type));
        if (p_type == 3 /* PT_INTERP */) {
            return 1;
        }
    }
    return 0;
}

// Whether the interpreter of a 64-bit ELF is Android's own linker (/system/bin/linker64). A Go
// program built with GOOS=android is a PIE that asks for it, so it has a PT_INTERP and looks like a
// dynamic program, but it has no C library and makes its own system calls like every Go program
// (#42). `h` holds the `n` first bytes of the file; the program headers usually are among them.
static int elf_interp_is_android(int fd, const unsigned char *h, ssize_t n) {
    if (n < 64 || h[4] != 2) return 0;
    uint64_t phoff = 0;
    uint16_t phentsize = 0, phnum = 0;
    memcpy(&phoff, h + 32, sizeof(phoff));
    memcpy(&phentsize, h + 54, sizeof(phentsize));
    memcpy(&phnum, h + 56, sizeof(phnum));
    if (phoff == 0 || phoff > (1ULL << 40) || phentsize < 56 || phentsize > 4096 || phnum == 0) return 0;
    for (int i = 0; i < phnum && i < 128; i++) {
        unsigned char e[56];
        uint64_t off = phoff + (uint64_t)i * phentsize;
        if (off + sizeof(e) <= (uint64_t)n) {
            memcpy(e, h + off, sizeof(e));
        } else if (pread(fd, e, sizeof(e), (off_t)off) != (ssize_t)sizeof(e)) {
            return 0;
        }
        uint32_t p_type = 0;
        memcpy(&p_type, e, sizeof(p_type));
        if (p_type != 3 /* PT_INTERP */) continue;
        uint64_t p_offset = 0, p_filesz = 0;
        memcpy(&p_offset, e + 8, sizeof(p_offset));
        memcpy(&p_filesz, e + 32, sizeof(p_filesz));
        char interp[48];
        size_t want = p_filesz < sizeof(interp) - 1 ? (size_t)p_filesz : sizeof(interp) - 1;
        if (want == 0 || p_offset > (1ULL << 40)) return 0;
        ssize_t got = pread(fd, interp, want, (off_t)p_offset);
        if (got <= 0) return 0;
        interp[got] = '\0';
        return strncmp(interp, "/system/bin/linker", 18) == 0;
    }
    return 0;
}

// The kernel follows at most four nested "#!" interpreters, then fails with ELOOP.
#define CORTEX_MAX_SHEBANG_DEPTH 4

// What execve()/posix_spawn() need to know about the file they are about to start, from a
// single open()/read() (they used to open it up to three times).
struct exec_probe {
    char hdr[256];      // first bytes of the file, NUL-terminated for "#!" parsing
    ssize_t n;          // bytes read; -1 when the file could not be opened
    int is_elf;
    int is_dynamic;     // ELF with PT_INTERP: has to be started through ld.so
    int android_interp; // AArch64 ELF whose PT_INTERP is Android's linker (a Go program for GOOS=android)
    uint16_t e_machine;
    mode_t mode;        // st_mode, filled in for dynamic ELF files only
    int runpath_is_rpath; // runpath holds a DT_RPATH (searched before LD_LIBRARY_PATH), not a DT_RUNPATH
    char runpath[1024]; // DT_RUNPATH (else DT_RPATH) of a dynamic ELF as written in it, or ""
};

// The DT_RUNPATH of a dynamic ELF (its DT_RPATH when it has none, as ld.so does) into `out`, as
// written in the file. ld.so looks for the program's libraries there, but it opens those
// directories itself, without the hook: an absolute one such as /usr/lib/aarch64-linux-gnu/android
// (Ubuntu's adb and fastboot keep their own libbase, liblog, libssl... there) is looked for in
// Android's tree and the program does not start. The exec adds the rootfs copies to the
// --library-path it gives ld.so (build_ld_library_path). Returns 1 for a DT_RUNPATH, 2 for a
// DT_RPATH, 0 when there is neither. The headers are read in pieces, so that their number does
// not matter; a list longer than `out` keeps its first whole entries (ld.so still has the rest).
static int elf_read_dynamic(int fd, const unsigned char *h, ssize_t n, char *out, size_t outsz,
                            char *needed, size_t needed_size, int *needed_count);
static int elf_read_dynamic_string(int fd, const unsigned char *h, ssize_t n, int want_soname, char *out, size_t outsz,
                                   char *needed, size_t needed_size, int *needed_count);

static int elf_read_runpath(int fd, const unsigned char *h, ssize_t n, char *out, size_t outsz) {
    return elf_read_dynamic(fd, h, n, out, outsz, NULL, 0, NULL);
}

// The DT_SONAME of a library: 1 and `out`, or 0
static int elf_read_soname(int fd, const unsigned char *h, ssize_t n, char *out, size_t outsz) {
    return elf_read_dynamic_string(fd, h, n, 1, out, outsz, NULL, 0, NULL) == 1;
}

// elf_read_runpath(), and with `needed` the DT_NEEDED names too: one after the other, each ended by a
// NUL, their number in *needed_count (as many as fit).
#define ELF_MAX_NEEDED 128
static int elf_read_dynamic(int fd, const unsigned char *h, ssize_t n, char *out, size_t outsz,
                            char *needed, size_t needed_size, int *needed_count) {
    return elf_read_dynamic_string(fd, h, n, 0, out, outsz, needed, needed_size, needed_count);
}

static int elf_read_dynamic_string(int fd, const unsigned char *h, ssize_t n, int want_soname, char *out, size_t outsz,
                                   char *needed, size_t needed_size, int *needed_count) {
    if (needed_count) *needed_count = 0;
    if (!out || outsz < 2) return 0;
    out[0] = '\0';
    if (n < 52 || h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[5] != 1 /* LSB */) return 0;
    int is_64 = (h[4] == 2);
    if (!is_64 && h[4] != 1) return 0;
    if (is_64 && n < 64) return 0;
    uint64_t phoff = 0;
    uint16_t phentsize = 0, phnum = 0;
    if (is_64) {
        memcpy(&phoff, h + 32, 8);
        memcpy(&phentsize, h + 54, 2);
        memcpy(&phnum, h + 56, 2);
    } else {
        uint32_t off32 = 0;
        memcpy(&off32, h + 28, 4);
        phoff = off32;
        memcpy(&phentsize, h + 42, 2);
        memcpy(&phnum, h + 44, 2);
    }
    size_t ph_size = is_64 ? 56 : 32;
    if (phoff == 0 || phoff > (1ULL << 40) || phentsize < ph_size || phentsize > 1024 || phnum == 0) return 0;

    // PT_DYNAMIC, and the PT_LOAD segments that map an address of the file to its offset
    unsigned char buf[2048];
    uint64_t dyn_off = 0, dyn_size = 0;
    uint64_t load_vaddr[16], load_off[16], load_size[16];
    int loads = 0;
    size_t per_read = sizeof(buf) / phentsize;
    for (size_t first = 0; first < phnum; first += per_read) {
        size_t count = phnum - first < per_read ? phnum - first : per_read;
        size_t bytes = count * phentsize;
        if (pread(fd, buf, bytes, (off_t)(phoff + first * phentsize)) != (ssize_t)bytes) return 0;
        for (size_t i = 0; i < count; i++) {
            const unsigned char *e = buf + i * phentsize;
            uint32_t type = 0;
            memcpy(&type, e, 4);
            uint64_t off = 0, vaddr = 0, filesz = 0;
            if (is_64) {
                memcpy(&off, e + 8, 8);
                memcpy(&vaddr, e + 16, 8);
                memcpy(&filesz, e + 32, 8);
            } else {
                uint32_t v = 0;
                memcpy(&v, e + 4, 4); off = v;
                memcpy(&v, e + 8, 4); vaddr = v;
                memcpy(&v, e + 16, 4); filesz = v;
            }
            if (type == 2 /* PT_DYNAMIC */) {
                dyn_off = off;
                dyn_size = filesz;
            } else if (type == 1 /* PT_LOAD */ && loads < 16) {
                load_vaddr[loads] = vaddr;
                load_off[loads] = off;
                load_size[loads] = filesz;
                loads++;
            }
        }
    }
    if (dyn_size == 0 || dyn_off > (1ULL << 40)) return 0;
    if (dyn_size > (1u << 20)) dyn_size = 1u << 20;

    size_t ent = is_64 ? 16 : 8;
    uint64_t strtab = 0, runpath = 0, rpath = 0;
    int has_strtab = 0, has_runpath = 0, has_rpath = 0, done = 0;
    uint64_t needed_at[ELF_MAX_NEEDED];
    int nneeded = 0;
    for (uint64_t at = 0; at + ent <= dyn_size && !done;) {
        size_t want = dyn_size - at < sizeof(buf) ? (size_t)(dyn_size - at) : sizeof(buf);
        want -= want % ent;
        ssize_t got = pread(fd, buf, want, (off_t)(dyn_off + at));
        if (got < (ssize_t)ent) break;
        for (size_t i = 0; i + ent <= (size_t)got; i += ent) {
            int64_t tag = 0;
            uint64_t val = 0;
            if (is_64) {
                memcpy(&tag, buf + i, 8);
                memcpy(&val, buf + i + 8, 8);
            } else {
                int32_t tv = 0;
                uint32_t vv = 0;
                memcpy(&tv, buf + i, 4);
                memcpy(&vv, buf + i + 4, 4);
                tag = tv;
                val = vv;
            }
            if (tag == 0 /* DT_NULL */) { done = 1; break; }
            if (tag == 5 /* DT_STRTAB */) { strtab = val; has_strtab = 1; }
            else if (tag == (want_soname ? 14 /* DT_SONAME */ : 29 /* DT_RUNPATH */)) { runpath = val; has_runpath = 1; }
            else if (want_soname) continue;
            else if (tag == 15 /* DT_RPATH */) { rpath = val; has_rpath = 1; }
            else if (tag == 1 /* DT_NEEDED */ && needed && nneeded < ELF_MAX_NEEDED) needed_at[nneeded++] = val;
        }
        at += (uint64_t)got - (uint64_t)got % ent;
    }
    // without a RUNPATH the names of what it needs are still wanted, when asked for
    int has_path = has_runpath || has_rpath;
    if (!has_strtab || (!has_path && !(needed && nneeded > 0))) return 0;
    uint64_t str_index = has_runpath ? runpath : rpath;

    // DT_STRTAB is an address: the file offset is that of the PT_LOAD segment holding it
    uint64_t strtab_off = 0;
    int mapped = 0;
    for (int i = 0; i < loads; i++) {
        if (strtab >= load_vaddr[i] && strtab - load_vaddr[i] < load_size[i]) {
            strtab_off = load_off[i] + (strtab - load_vaddr[i]);
            mapped = 1;
            break;
        }
    }
    if (!mapped || str_index > (1ULL << 32)) return 0;
    if (needed && needed_count && needed_size > 0) {
        size_t used = 0;
        for (int i = 0; i < nneeded; i++) {
            char name[256];
            ssize_t got = pread(fd, name, sizeof(name) - 1, (off_t)(strtab_off + needed_at[i]));
            if (got <= 0) continue;
            name[got] = '\0';
            size_t len = strnlen(name, (size_t)got);
            if (len == 0 || len == (size_t)got || used + len + 1 > needed_size) continue;
            memcpy(needed + used, name, len + 1);
            used += len + 1;
            (*needed_count)++;
        }
    }
    if (!has_path) return 0;
    ssize_t len = pread(fd, out, outsz - 1, (off_t)(strtab_off + str_index));
    if (len <= 0) {
        out[0] = '\0';
        return 0;
    }
    out[len] = '\0';
    if (strnlen(out, (size_t)len) == (size_t)len) {
        // Longer than `out`: its whole entries up to there
        char *last = strrchr(out, ':');
        if (!last) {
            out[0] = '\0';
            return 0;
        }
        *last = '\0';
    }
    if (out[0] == '\0') return 0;
    return has_runpath ? 1 : 2;
}

// A program that loads its own loader (#90): no PT_INTERP, yet libraries it needs. Android's musl
// tools are built so (the NDK's linux-arm64 clang, lld, llvm-*): a small start-up, relinterp, finds
// the musl loader (libc_musl.so) in the program's RUNPATH, where $ORIGIN is the directory that
// readlink("/proc/self/exe") names. Started through the runner (cortex-exec), that is the runner's
// directory, so it never found it: "unable to find loader libc_musl.so in rpath $ORIGIN:...".
// relinterp and the musl loader look in LD_LIBRARY_PATH first, without $ORIGIN: the directories of
// the RUNPATH, with the program's own directory for $ORIGIN, into out (":" between them). 1 for such
// a program, 0 for another.
static int relinterp_lib_path(const char *path, char *out, size_t outsz) {
    if (!path || !out || outsz < 2) return 0;
    out[0] = '\0';
    int fd = (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return 0;
    unsigned char h[256];
    ssize_t n = pread(fd, h, sizeof(h), 0);
    char runpath[1024], needed[2048];
    int needed_count = 0;
    if (n > 0) elf_read_dynamic(fd, h, n, runpath, sizeof(runpath), needed, sizeof(needed), &needed_count);
    // the program's real directory, as /proc/self/exe would give it (links followed)
    char fdlink[64], origin[PATH_MAX];
    snprintf(fdlink, sizeof(fdlink), "/proc/self/fd/%d", fd);
    ssize_t len = (ssize_t)syscall(SYS_readlinkat, AT_FDCWD, fdlink, origin, sizeof(origin) - 1);
    syscall(SYS_close, fd);
    if (n <= 0 || needed_count == 0 || len <= 0) return 0;
    origin[len] = '\0';
    char *slash = strrchr(origin, '/');
    if (!slash) return 0;
    if (slash == origin) slash[1] = '\0';
    else *slash = '\0';
    if (runpath[0] == '\0') snprintf(runpath, sizeof(runpath), "$ORIGIN");

    size_t o = 0;
    char *save = NULL;
    for (char *entry = strtok_r(runpath, ":", &save); entry; entry = strtok_r(NULL, ":", &save)) {
        char dir[PATH_MAX], rbuf[PATH_MAX];
        const char *d = entry;
        char *dollar = strchr(entry, '$');
        if (dollar) {
            const char *after = NULL;
            if (strncmp(dollar, "$ORIGIN", 7) == 0) after = dollar + 7;
            else if (strncmp(dollar, "${ORIGIN}", 9) == 0) after = dollar + 9;
            if (!after) continue;
            if ((size_t)snprintf(dir, sizeof(dir), "%.*s%s%s", (int)(dollar - entry), entry, origin, after) >= sizeof(dir)) continue;
            d = dir;
        } else if (entry[0] == '/') {
            d = rewrite_path_in_root(entry, rbuf, sizeof(rbuf)); // an Ubuntu directory
        } else {
            continue;
        }
        size_t dl = strlen(d);
        if (o + dl + 2 > outsz) break;
        if (o) out[o++] = ':';
        memcpy(out + o, d, dl);
        o += dl;
        out[o] = '\0';
    }
    return o > 0;
}

// Appends dir[0..len) to the ':'-separated out_buf[0..used) unless it is there already.
static size_t append_lib_dir(char *out_buf, size_t out_size, size_t used, const char *dir, size_t len) {
    if (len == 0 || lib_dir_list_has(out_buf, dir, len)) return used;
    size_t need = (used > 0 ? 1 : 0) + len;
    if (used + need >= out_size) return used;
    if (used > 0) out_buf[used++] = ':';
    memcpy(out_buf + used, dir, len);
    used += len;
    out_buf[used] = '\0';
    return used;
}

// The directories of `runpath` (a DT_RUNPATH or DT_RPATH), in their order, appended to
// out_buf[0..used): the absolute ones that lie in the rootfs mapped into it, and those that start
// with $ORIGIN with it replaced by the directory of `exe` (the program's real path, in the rootfs
// already), so that both keep their places. ld.so opens them itself, without the hook, so
// /usr/lib/aarch64-linux-gnu/android would be looked for in Android's tree. Others ($LIB,
// $PLATFORM, directories outside the rootfs) are left to ld.so. Returns the new length.
static size_t append_runpath_dirs(char *out_buf, size_t out_size, size_t used, const char *runpath, const char *exe) {
    size_t origin_len = 0;
    if (exe) {
        const char *slash = strrchr(exe, '/');
        if (slash) origin_len = slash > exe ? (size_t)(slash - exe) : 1;
    }
    for (const char *p = runpath; p && *p;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > 0 && len < PATH_MAX) {
            char tok[PATH_MAX];
            memcpy(tok, p, len);
            tok[len] = '\0';
            size_t skip = 0;
            if (strncmp(tok, "$ORIGIN", 7) == 0) skip = 7;
            else if (strncmp(tok, "${ORIGIN}", 9) == 0) skip = 9;
            if (skip && (tok[skip] == '\0' || tok[skip] == '/') && origin_len > 0 && !strchr(tok + skip, '$')) {
                char full[PATH_MAX];
                size_t rest = len - skip;
                if (origin_len + rest < sizeof(full)) {
                    memcpy(full, exe, origin_len);
                    memcpy(full + origin_len, tok + skip, rest);
                    full[origin_len + rest] = '\0';
                    used = append_lib_dir(out_buf, out_size, used, full, origin_len + rest);
                }
            } else if (tok[0] == '/' && len > 1 && !strchr(tok, '$')) {
                char rw_buf[PATH_MAX];
                const char *rw = rewrite_path_in_root(tok, rw_buf, sizeof(rw_buf));
                if (strcmp(rw, tok) != 0) used = append_lib_dir(out_buf, out_size, used, rw, strlen(rw));
            }
        }
        if (!end) break;
        p = end + 1;
    }
    return used;
}

// Whether dir[0..len) is one of the rootfs library directories Cortex adds itself (also what its
// shells export in LD_LIBRARY_PATH).
static int is_rootfs_default_lib_dir(const char *dir, size_t len) {
    if (len <= g_cortex_root_len || memcmp(dir, g_cortex_root, g_cortex_root_len) != 0) return 0;
    const char *rel = dir + g_cortex_root_len;
    size_t rel_len = len - g_cortex_root_len;
    for (size_t i = 0; i < sizeof(k_rootfs_lib_dirs) / sizeof(k_rootfs_lib_dirs[0]); i++) {
        if (strlen(k_rootfs_lib_dirs[i]) == rel_len && memcmp(k_rootfs_lib_dirs[i], rel, rel_len) == 0) return 1;
    }
    return 0;
}

// Where the program is among the arguments of ld.so started directly (ldd runs "ld.so PROGRAM" with
// LD_TRACE_LOADED_OBJECTS set; "ld.so --list PROGRAM" and "ld.so --verify PROGRAM" are the same): its
// index, or -1 when there is none; *has_library_path says whether the caller gives --library-path itself.
static int ldso_program_index(char *const argv[], int *has_library_path) {
    if (has_library_path) *has_library_path = 0;
    if (!argv || !argv[0]) return -1;
    static const char *const with_value[] = { "--library-path", "--preload", "--argv0", "--inhibit-rpath", "--audit",
                                              "--glibc-hwcaps-prepend", "--glibc-hwcaps-mask" };
    for (int i = 1; argv[i]; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--library-path") == 0 && has_library_path) *has_library_path = 1;
        if (a[0] != '-' || a[1] != '-') return i;
        if (a[2] == '\0') return argv[i + 1] ? i + 1 : -1;
        int takes_value = 0;
        for (size_t k = 0; k < sizeof(with_value) / sizeof(with_value[0]); k++) {
            if (strcmp(a, with_value[k]) == 0) takes_value = 1;
        }
        if (takes_value) {
            if (!argv[i + 1]) return -1;
            i++;
        }
    }
    return -1;
}

// ---- dlopen() of a library with a RUNPATH ---------------------------------------------------
// A library that a program loads with dlopen() looks for its own dependencies in its RUNPATH, which ld.so
// opens without the hook: PulseAudio's modules (RUNPATH /usr/lib/aarch64-linux-gnu/pulseaudio) and many
// plugins did not load. Before the real dlopen(), the dependencies found in the rootfs copies of those
// directories are loaded by their full path, depth first; ld.so then finds them loaded, by their name.
// The RUNPATH can be a dependency's own: a plugin that needs libpulse.so.0, which ld.so finds, which
// needs libpulsecommon in its RUNPATH (XFCE's panel asked to restart its PulseAudio plugin forever).
// So the dependencies ld.so finds itself are walked as well, and only what lies in a RUNPATH is loaded.
#define DLOPEN_PRELOAD_DEPTH 6

// dir/name of the first directory of `dirs` ("a:b:c") that has `name`, into out. Returns 1 when found.
static int find_in_lib_dirs(const char *dirs, const char *name, char *out, size_t outsz) {
    size_t name_len = strlen(name);
    for (const char *p = dirs; p && *p;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > 0 && len + 1 + name_len < outsz) {
            memcpy(out, p, len);
            out[len] = '/';
            memcpy(out + len + 1, name, name_len + 1);
            int probe_fd = (int)syscall(SYS_openat, AT_FDCWD, out, O_PATH | O_CLOEXEC);
            if (probe_fd >= 0) {
                syscall(SYS_close, probe_fd);
                return 1;
            }
        }
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

// The directories ld.so looks for a library of the program in (LD_LIBRARY_PATH or the --library-path
// it was started with, then its own), as "a:b:c" in out. Returns its length, 0 when it is not known.
static size_t ldso_search_dirs(void *(*orig_dlopen)(const char *, int), char *out, size_t outsz) {
    out[0] = '\0';
    void *self = orig_dlopen(NULL, RTLD_LAZY);
    if (!self) return 0;
    size_t used = 0;
    Dl_serinfo size;
    if (dlinfo(self, RTLD_DI_SERINFOSIZE, &size) == 0 && size.dls_size >= sizeof(size) && size.dls_size < (1u << 20)) {
        // zeroed, and every name checked to lie in it: the list can change between the two calls
        // (another thread loading a library), and what the second leaves unwritten is then not read
        Dl_serinfo *info = (Dl_serinfo *)calloc(1, size.dls_size);
        if (info) {
            info->dls_size = size.dls_size;
            info->dls_cnt = size.dls_cnt;
            const char *lo = (const char *)info, *hi = lo + size.dls_size;
            if (dlinfo(self, RTLD_DI_SERINFO, info) == 0) {
                unsigned cnt = info->dls_cnt < size.dls_cnt ? info->dls_cnt : size.dls_cnt;
                for (unsigned i = 0; i < cnt; i++) {
                    if ((const char *)&info->dls_serpath[i + 1] > hi) break;
                    const char *dir = info->dls_serpath[i].dls_name;
                    if (!dir || dir < lo || dir >= hi) continue;
                    size_t len = strnlen(dir, (size_t)(hi - dir));
                    if (len == 0 || len == (size_t)(hi - dir) || dir[0] != '/' || used + len + 2 > outsz) continue;
                    if (used) out[used++] = ':';
                    memcpy(out + used, dir, len);
                    used += len;
                    out[used] = '\0';
                }
            }
            free(info);
        }
    }
    dlclose(self);
    return used;
}

// What one walk carries along: ldso_search_dirs(), read when first needed, and the libraries it
// has read already (several of them need the same ones: each is read once)
#define DLOPEN_WALK_SEEN 96
struct dlopen_walk {
    char *search;
    size_t search_size;
    int search_read;
    uint64_t seen[DLOPEN_WALK_SEEN];
    int nseen;
};

static uint64_t dlopen_walk_hash(const char *path) {
    uint64_t h = 1469598103934665603ULL; // FNV-1a
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) h = (h ^ *p) * 1099511628211ULL;
    return h ? h : 1;
}

static int dlopen_preload_deps_in(const char *path, void *(*orig_dlopen)(const char *, int), int depth, struct dlopen_walk *walk) {
    if (depth > DLOPEN_PRELOAD_DEPTH || !path || path[0] != '/') return 0;
    uint64_t hash = dlopen_walk_hash(path);
    for (int i = 0; i < walk->nseen; i++) {
        if (walk->seen[i] == hash) return 0;
    }
    if (walk->nseen == DLOPEN_WALK_SEEN) return 0; // a tree this wide is not walked to its end
    walk->seen[walk->nseen++] = hash;
    int fd = (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    unsigned char hdr[64];
    ssize_t n = pread(fd, hdr, sizeof(hdr), 0);
    char runpath[1024];
    char needed[4096];
    int count = 0;
    runpath[0] = '\0';
    // 1: a DT_RUNPATH, 2: a DT_RPATH, 0: neither
    int kind = n > 0 ? elf_read_dynamic(fd, hdr, n, runpath, sizeof(runpath), needed, sizeof(needed), &count) : 0;
    syscall(SYS_close, fd);
    if (count == 0) return 0;
    // the RUNPATH's directories, mapped into the rootfs ($ORIGIN from this library's own place)
    char dirs[PATH_MAX * 2];
    dirs[0] = '\0';
    append_runpath_dirs(dirs, sizeof(dirs), 0, runpath, path);
    int loaded = 0;
    const char *name = needed;
    for (int i = 0; i < count; i++, name += strlen(name) + 1) {
        if (strchr(name, '/')) continue;
        void *already = orig_dlopen(name, RTLD_LAZY | RTLD_NOLOAD);
        if (already) {
            dlclose(already);
            continue;
        }
        // In ld.so's order: a DT_RPATH comes before the directories it looks in for every library
        // (LD_LIBRARY_PATH or --library-path), a DT_RUNPATH after them. A library that is in both
        // must be the one ld.so takes, or the wrong one of the two would be loaded under its name.
        char candidate[PATH_MAX];
        int found = 0, in_runpath = 0;
        if (kind == 2) found = in_runpath = find_in_lib_dirs(dirs, name, candidate, sizeof(candidate));
        if (!found) {
            if (!walk->search_read) {
                ldso_search_dirs(orig_dlopen, walk->search, walk->search_size);
                walk->search_read = 1;
            }
            found = find_in_lib_dirs(walk->search, name, candidate, sizeof(candidate));
        }
        if (!found && kind != 2) found = in_runpath = find_in_lib_dirs(dirs, name, candidate, sizeof(candidate));
        if (!found) continue;
        // what it needs may be in its own RUNPATH, whoever finds it
        loaded += dlopen_preload_deps_in(candidate, orig_dlopen, depth + 1, walk);
        // one that ld.so finds itself is left to it
        if (in_runpath && orig_dlopen(candidate, RTLD_LAZY | RTLD_LOCAL)) loaded++;
    }
    return loaded;
}

// `name` is the library asked for: a path (in the rootfs already), or a name that ld.so looks for
static int dlopen_preload_deps(const char *name, void *(*orig_dlopen)(const char *, int)) {
    if (!name || !name[0]) return 0;
    struct dlopen_walk *walk = (struct dlopen_walk *)calloc(1, sizeof(*walk) + PATH_MAX * 4);
    if (!walk) return 0;
    walk->search = (char *)(walk + 1);
    walk->search_size = PATH_MAX * 4;
    int loaded = 0;
    char found[PATH_MAX];
    if (name[0] != '/' && !strchr(name, '/')) {
        ldso_search_dirs(orig_dlopen, walk->search, walk->search_size);
        walk->search_read = 1;
        name = find_in_lib_dirs(walk->search, name, found, sizeof(found)) ? found : NULL;
    } else if (name[0] != '/') {
        // "./plugins/x.so": from the directory the program is in (the kernel's name for it, which
        // is in the rootfs already), only to read the file; ld.so is asked with the caller's words
        long cwd_len = syscall(SYS_getcwd, found, sizeof(found));
        size_t at = cwd_len > 0 ? strnlen(found, sizeof(found)) : 0;
        if (at > 0 && found[0] == '/' && at + 1 + strlen(name) < sizeof(found)) {
            found[at] = '/';
            strcpy(found + at + 1, name);
            name = found;
        } else {
            name = NULL;
        }
    }
    if (name && name[0] == '/') loaded = dlopen_preload_deps_in(name, orig_dlopen, 0, walk);
    free(walk);
    return loaded;
}

// ---- /etc/ld.so.conf -------------------------------------------------------------------------
// The library directories of /etc/ld.so.conf and the files it includes (/etc/ld.so.conf.d/*.conf),
// mapped into the rootfs. On Linux, ldconfig turns them into /etc/ld.so.cache, which ld.so reads.
// Here ld.so would read Android's /etc/ld.so.cache, and the paths in the cache are not mapped into
// the rootfs either, so the exec hands the directories to ld.so in --library-path instead. They are
// read again only when /etc/ld.so.conf, /etc/ld.so.conf.d or /etc/ld.so.cache changes: a .conf file
// added or removed counts at once, an edit of one after ldconfig, as on Linux.
#define LDCONF_MAX_DEPTH 4
#define LDCONF_MAX_INCLUDES 64

struct ldconf_sig {
    int64_t t[6]; // mtimes (seconds, nanoseconds) of ld.so.conf, ld.so.conf.d and ld.so.cache; 0 if missing
};

static struct {
    int valid;
    struct ldconf_sig sig;
    char root[PATH_MAX];
    char dirs[PATH_MAX * 2];
} g_ldconf;
static pthread_mutex_t g_ldconf_lock = PTHREAD_MUTEX_INITIALIZER;

// fstatat() behind the hook's stat emulation (which would map the hard link table in a child that is
// about to exec): only the times are wanted.
static int ldconf_stat_time(const char *real, int64_t *sec, int64_t *nsec) {
    static int (*f)(int, const char *, struct stat64 *, int) = NULL;
    int (*fn)(int, const char *, struct stat64 *, int) = __atomic_load_n(&f, __ATOMIC_RELAXED);
    if (!fn) {
        fn = (int (*)(int, const char *, struct stat64 *, int))dlsym(RTLD_NEXT, "fstatat64");
        if (!fn) return -1;
        __atomic_store_n(&f, fn, __ATOMIC_RELAXED);
    }
    struct stat64 st;
    if (fn(AT_FDCWD, real, &st, 0) != 0) return -1;
    *sec = (int64_t)st.st_mtim.tv_sec;
    *nsec = (int64_t)st.st_mtim.tv_nsec;
    return 0;
}

static void ldconf_signature(struct ldconf_sig *sig) {
    static const char *const files[3] = { "/etc/ld.so.conf", "/etc/ld.so.conf.d", "/etc/ld.so.cache" };
    for (int i = 0; i < 3; i++) {
        char path[PATH_MAX];
        size_t n = cortex_append(path, sizeof(path), 0, g_cortex_root, g_cortex_root_len);
        cortex_append(path, sizeof(path), n, files[i], strlen(files[i]));
        if (ldconf_stat_time(path, &sig->t[i * 2], &sig->t[i * 2 + 1]) != 0) {
            sig->t[i * 2] = 0;
            sig->t[i * 2 + 1] = 0;
        }
    }
}

// The whole of the rootfs file `logical` (an absolute path inside Ubuntu) into buf, NUL-terminated.
static ssize_t ldconf_read(const char *logical, char *buf, size_t bufsz) {
    char rw_buf[PATH_MAX];
    const char *real = rewrite_path_in_root(logical, rw_buf, sizeof(rw_buf));
    int fd = (int)syscall(SYS_openat, AT_FDCWD, real, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t got = 0;
    while (got + 1 < bufsz) {
        ssize_t n = (ssize_t)syscall(SYS_read, fd, buf + got, bufsz - 1 - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    syscall(SYS_close, fd);
    buf[got] = '\0';
    return (ssize_t)got;
}

static int ldconf_name_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void ldconf_parse_file(const char *logical, char *out, size_t outsz, size_t *used, int depth, int *includes);

// include PATTERN: the files of one directory that match a shell pattern, in name order (as glob()).
// Patterns in the directory part are not supported (Ubuntu uses /etc/ld.so.conf.d/*.conf).
static void ldconf_include(const char *pattern, char *out, size_t outsz, size_t *used, int depth, int *includes) {
    const char *slash = strrchr(pattern, '/');
    if (!slash || slash == pattern) return;
    size_t dir_len = (size_t)(slash - pattern);
    if (dir_len >= PATH_MAX || memchr(pattern, '*', dir_len) || memchr(pattern, '?', dir_len) || memchr(pattern, '[', dir_len)) return;
    char dir[PATH_MAX];
    memcpy(dir, pattern, dir_len);
    dir[dir_len] = '\0';
    const char *name_pattern = slash + 1;
    if (!strpbrk(name_pattern, "*?[")) {
        ldconf_parse_file(pattern, out, outsz, used, depth + 1, includes);
        return;
    }
    char rw_buf[PATH_MAX];
    const char *real = rewrite_path_in_root(dir, rw_buf, sizeof(rw_buf));
    int fd = (int)syscall(SYS_openat, AT_FDCWD, real, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    char names_buf[4096];
    char *names[LDCONF_MAX_INCLUDES];
    int count = 0;
    size_t names_used = 0;
    char dents[4096];
    for (;;) {
        long n = syscall(SYS_getdents64, fd, dents, sizeof(dents));
        if (n <= 0) break;
        for (long at = 0; at < n;) {
            unsigned short reclen;
            memcpy(&reclen, dents + at + 16, sizeof(reclen));
            const char *name = dents + at + 19;
            if (reclen == 0) break;
            size_t len = strnlen(name, (size_t)reclen - 19);
            if (count < LDCONF_MAX_INCLUDES && names_used + len + 1 <= sizeof(names_buf) &&
                fnmatch(name_pattern, name, FNM_PERIOD) == 0) {
                memcpy(names_buf + names_used, name, len + 1);
                names[count++] = names_buf + names_used;
                names_used += len + 1;
            }
            at += reclen;
        }
    }
    syscall(SYS_close, fd);
    qsort(names, (size_t)count, sizeof(names[0]), ldconf_name_cmp);
    for (int i = 0; i < count; i++) {
        char file[PATH_MAX];
        if (dir_len + 1 + strlen(names[i]) >= sizeof(file)) continue;
        snprintf(file, sizeof(file), "%s/%s", dir, names[i]);
        ldconf_parse_file(file, out, outsz, used, depth + 1, includes);
    }
}

// One ld.so.conf-style file: a directory per line, "include PATTERN..." (relative to the file's own
// directory), "#" comments, and the old "hwcap" lines, which are skipped as glibc does.
static void ldconf_parse_file(const char *logical, char *out, size_t outsz, size_t *used, int depth, int *includes) {
    if (depth > LDCONF_MAX_DEPTH || ++*includes > LDCONF_MAX_INCLUDES) return;
    char text[8192];
    if (ldconf_read(logical, text, sizeof(text)) < 0) return;
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next) *next++ = '\0';
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        while (*line == ' ' || *line == '\t' || *line == '\r') line++;
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == 0) {
            line = next;
            continue;
        }
        if (strncmp(line, "include", 7) == 0 && (line[7] == ' ' || line[7] == '\t')) {
            for (char *p = line + 8; *p;) {
                while (*p == ' ' || *p == '\t') p++;
                if (!*p) break;
                char *end = p;
                while (*end && *end != ' ' && *end != '\t') end++;
                char saved = *end;
                *end = '\0';
                char pattern[PATH_MAX];
                if (p[0] == '/') {
                    snprintf(pattern, sizeof(pattern), "%s", p);
                } else {
                    const char *slash = strrchr(logical, '/');
                    int base = slash ? (int)(slash - logical) : 0;
                    snprintf(pattern, sizeof(pattern), "%.*s/%s", base, logical, p);
                }
                ldconf_include(pattern, out, outsz, used, depth, includes);
                *end = saved;
                p = end;
            }
        } else if (strncmp(line, "hwcap", 5) == 0 && (line[5] == ' ' || line[5] == '\t')) {
            // ignored by ldconfig since glibc 2.37
        } else if (line[0] == '/') {
            // "DIR" or the old "DIR=TYPE" / "DIR TYPE"
            size_t dlen = strcspn(line, "= \t");
            while (dlen > 1 && line[dlen - 1] == '/') dlen--;
            if (dlen > 0 && dlen < PATH_MAX) {
                char dir[PATH_MAX];
                memcpy(dir, line, dlen);
                dir[dlen] = '\0';
                char rw_buf[PATH_MAX];
                const char *rw = rewrite_path_in_root(dir, rw_buf, sizeof(rw_buf));
                if (strcmp(rw, dir) != 0) *used = append_lib_dir(out, outsz, *used, rw, strlen(rw));
            }
        }
        line = next;
    }
}

static void ldconf_parse(char *out, size_t outsz) {
    out[0] = '\0';
    size_t used = 0;
    int includes = 0;
    ldconf_parse_file("/etc/ld.so.conf", out, outsz, &used, 0, &includes);
}

// ---- the RUNPATH of libraries ------------------------------------------------------------------
// A library's own DT_RUNPATH is where ld.so looks for what that library needs: librbd.so.1 names
// /usr/lib/aarch64-linux-gnu/ceph, where its libceph-common.so.2 is. ld.so opens that directory
// itself, without the hook, so it looked in Android's tree and fio ended with "libceph-common.so.2:
// cannot open shared object file". The exec cannot read every library a program will load (that
// would be paid by every program started), so the directories are collected the way ldconfig
// collects its cache: when ldconfig runs (after packages are installed) and when the list is not
// there yet, from the libraries in the directories ld.so searches, into a file of
// /etc/ld.so.conf.d that the exec reads like the others (after them: "zz"). A directory that is
// searched already, or does not exist, is not listed.
#define RUNPATH_CONF "/etc/ld.so.conf.d/zz-cortex-runpath.conf"
#define RUNPATH_CONF_NEW "/etc/ld.so.conf.d/.zz-cortex-runpath.new"
#define RUNPATH_CONF_MAX 4096
#define RUNPATH_SCAN_DIRS 32

static const char k_runpath_conf_head[] =
    "# Written by Cortex when ldconfig runs: the directories that libraries name in their RUNPATH,\n"
    "# which ld.so would look for outside Ubuntu's files. Written again each time: not for editing.\n";

struct runpath_scan {
    char all[PATH_MAX * 2];   // the directories to read, real paths
    char base[PATH_MAX * 2];  // those of them that are searched without this file
    char old[RUNPATH_CONF_MAX + sizeof(k_runpath_conf_head)];
    char text[RUNPATH_CONF_MAX + sizeof(k_runpath_conf_head)];
    size_t text_len;
    char dents[8192];
    uint64_t seen[RUNPATH_SCAN_DIRS][2]; // device and inode of the directories read (/lib is /usr/lib)
    int nseen;
};

// list without its entry dir[0..len)
static void lib_dir_list_remove(char *list, const char *dir, size_t len) {
    size_t out = 0;
    for (const char *p = list; *p;) {
        const char *end = strchr(p, ':');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (!(n == len && memcmp(p, dir, len) == 0)) {
            if (out > 0) list[out++] = ':';
            memmove(list + out, p, n);
            out += n;
        }
        if (!end) break;
        p = end + 1;
    }
    list[out] = '\0';
}

// One directory of a RUNPATH, as a path inside Ubuntu: a line of the file when it is new
static void runpath_scan_add(struct runpath_scan *scan, char *logical) {
    size_t len = strlen(logical);
    while (len > 1 && logical[len - 1] == '/') logical[--len] = '\0';
    if (logical[0] != '/' || len < 2 || len >= PATH_MAX || strpbrk(logical, "$:\n# \t")) return;
    char rw_buf[PATH_MAX];
    const char *real = rewrite_path_in_root(logical, rw_buf, sizeof(rw_buf));
    size_t real_len = strlen(real);
    if (strcmp(real, logical) == 0 || lib_dir_list_has(scan->base, real, real_len)) return;
    // a whole line of what was found so far
    for (const char *p = scan->text; (p = strstr(p, logical)) != NULL; p += len) {
        if (p > scan->text && p[-1] == '\n' && p[len] == '\n') return;
    }
    if (scan->text_len + len + 2 > sizeof(scan->text)) return;
    int fd = (int)syscall(SYS_openat, AT_FDCWD, real, O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    syscall(SYS_close, fd);
    memcpy(scan->text + scan->text_len, logical, len);
    scan->text_len += len;
    scan->text[scan->text_len++] = '\n';
    scan->text[scan->text_len] = '\0';
}

// The libraries of one directory (real path): the RUNPATH of each
static void runpath_scan_dir(struct runpath_scan *scan, const char *dir, size_t dir_len) {
    char real[PATH_MAX];
    if (dir_len == 0 || dir_len >= sizeof(real)) return;
    memcpy(real, dir, dir_len);
    real[dir_len] = '\0';
    int fd = (int)syscall(SYS_openat, AT_FDCWD, real, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    struct statx stx;
    if (syscall(SYS_statx, fd, "", AT_EMPTY_PATH, STATX_INO, &stx) == 0) {
        uint64_t dev = ((uint64_t)stx.stx_dev_major << 32) | stx.stx_dev_minor;
        for (int i = 0; i < scan->nseen; i++) {
            if (scan->seen[i][0] == dev && scan->seen[i][1] == stx.stx_ino) {
                syscall(SYS_close, fd);
                return;
            }
        }
        if (scan->nseen < RUNPATH_SCAN_DIRS) {
            scan->seen[scan->nseen][0] = dev;
            scan->seen[scan->nseen][1] = stx.stx_ino;
            scan->nseen++;
        }
    }
    for (;;) {
        long n = syscall(SYS_getdents64, fd, scan->dents, sizeof(scan->dents));
        if (n <= 0) break;
        for (long at = 0; at < n;) {
            unsigned short reclen;
            memcpy(&reclen, scan->dents + at + 16, sizeof(reclen));
            if (reclen == 0) break;
            unsigned char type = (unsigned char)scan->dents[at + 18];
            const char *name = scan->dents + at + 19;
            at += reclen;
            // the files themselves: a link names one of them (or one of another directory read)
            if ((type != DT_REG && type != DT_UNKNOWN) || !strstr(name, ".so")) continue;
            int lib = (int)syscall(SYS_openat, fd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            if (lib < 0) continue;
            unsigned char hdr[64];
            char runpath[1024];
            ssize_t got = pread(lib, hdr, sizeof(hdr), 0);
            int kind = got > 0 ? elf_read_runpath(lib, hdr, got, runpath, sizeof(runpath)) : 0;
            syscall(SYS_close, lib);
            if (!kind) continue;
            for (char *p = runpath; p && *p;) {
                char *end = strchr(p, ':');
                if (end) *end = '\0';
                // $ORIGIN is the library's own place, which ld.so knows: only the absolute ones
                char logical[PATH_MAX];
                if (p[0] == '/' && strlen(p) < sizeof(logical)) {
                    snprintf(logical, sizeof(logical), "%s", p);
                    normalize_path(logical);
                    runpath_scan_add(scan, logical);
                }
                p = end ? end + 1 : NULL;
            }
        }
    }
    syscall(SYS_close, fd);
}

// Whether the list is not there and can be written: a system whose /etc/ld.so.conf.d is gone or
// cannot be written is not read through by every program that starts
static int runpath_conf_missing(void) {
    char rw_buf[PATH_MAX], dir_buf[PATH_MAX];
    const char *real = rewrite_path_in_root(RUNPATH_CONF, rw_buf, sizeof(rw_buf));
    // The kernel's answer: this library's faccessat() says yes to "can it be written" as root would
    if (cortex_libc_syscall(SYS_faccessat, AT_FDCWD, real, F_OK) == 0) return 0;
    const char *dir = rewrite_path_in_root("/etc/ld.so.conf.d", dir_buf, sizeof(dir_buf));
    return cortex_libc_syscall(SYS_faccessat, AT_FDCWD, dir, W_OK | X_OK) == 0;
}

// Reads the libraries and writes the file when what it should hold changed
static void runpath_conf_refresh(void) {
    if (g_cortex_root[0] == '\0') return;
    // not on the stack: this runs in the child of a fork that is about to exec
    struct runpath_scan *scan = (struct runpath_scan *)mmap(NULL, sizeof(*scan), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (scan == MAP_FAILED) return;
    ldconf_parse(scan->all, sizeof(scan->all));
    size_t used = strlen(scan->all);
    append_rootfs_lib_dirs_missing_from(scan->all, sizeof(scan->all), used, used > 0, scan->all);
    memcpy(scan->base, scan->all, sizeof(scan->base));
    ssize_t old_len = ldconf_read(RUNPATH_CONF, scan->old, sizeof(scan->old));
    if (old_len > 0) {
        // what the file itself adds does not count as searched: it would drop out of the new one
        char *save = NULL;
        char copy[sizeof(scan->old)];
        memcpy(copy, scan->old, (size_t)old_len + 1);
        for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            if (line[0] != '/') continue;
            char rw_buf[PATH_MAX];
            const char *real = rewrite_path_in_root(line, rw_buf, sizeof(rw_buf));
            lib_dir_list_remove(scan->base, real, strlen(real));
        }
    }
    memcpy(scan->text, k_runpath_conf_head, sizeof(k_runpath_conf_head));
    scan->text_len = sizeof(k_runpath_conf_head) - 1;
    for (const char *p = scan->all; *p;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        runpath_scan_dir(scan, p, len);
        if (!end) break;
        p = end + 1;
    }
    if (old_len < 0 || (size_t)old_len != scan->text_len || memcmp(scan->old, scan->text, scan->text_len) != 0) {
        char new_buf[PATH_MAX], final_buf[PATH_MAX];
        const char *tmp = rewrite_path_in_root(RUNPATH_CONF_NEW, new_buf, sizeof(new_buf));
        const char *final = rewrite_path_in_root(RUNPATH_CONF, final_buf, sizeof(final_buf));
        int fd = (int)syscall(SYS_openat, AT_FDCWD, tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) {
            ssize_t written = (ssize_t)syscall(SYS_write, fd, scan->text, scan->text_len);
            syscall(SYS_close, fd);
            if (written != (ssize_t)scan->text_len || syscall(SYS_renameat, AT_FDCWD, tmp, AT_FDCWD, final) != 0) {
                syscall(SYS_unlinkat, AT_FDCWD, tmp, 0);
            }
        }
    }
    munmap(scan, sizeof(*scan));
}

// "ldconfig -p" prints the libraries that ld.so finds by name. Programs ask it what is installed
// (Playwright's check of the libraries its browsers need, Python's ctypes.util.find_library()), and it
// printed nothing: ldconfig has no cache to read here (#128). The list is made from the directories
// that ld.so searches, as the cache would be: a library under its soname, and a link named *.so.
struct ldcache_entry {
    char *name;
    const char *dir; // inside Ubuntu
    int order;       // the directory's place in the search
};

static int ldcache_entry_cmp(const void *a, const void *b) {
    const struct ldcache_entry *x = (const struct ldcache_entry *)a, *y = (const struct ldcache_entry *)b;
    int c = strverscmp(y->name, x->name); // the last name first, as ldconfig prints them
    return c != 0 ? c : x->order - y->order;
}

static void ldcache_write(const char *text, size_t len) {
    while (len > 0) {
        ssize_t n = (ssize_t)cortex_libc_syscall(SYS_write, STDOUT_FILENO, text, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        text += n;
        len -= (size_t)n;
    }
}

#define LDCACHE_DIRS 64
static void ldconfig_print_cache(void) {
    if (g_cortex_root[0] == '\0') return;
#if defined(__LP64__)
    const unsigned char elf_class = 2;
    const uint16_t machine = 183; // EM_AARCH64
    static const char kind[] = "libc6,AArch64";
#else
    const unsigned char elf_class = 1;
    const uint16_t machine = 40; // EM_ARM
    static const char kind[] = "libc6,hard-float";
#endif
    char dirs[PATH_MAX * 2];
    ldconf_parse(dirs, sizeof(dirs));
    size_t used = strlen(dirs);
    append_rootfs_lib_dirs_missing_from(dirs, sizeof(dirs), used, used > 0, dirs);
    struct ldcache_entry *list = NULL;
    size_t count = 0, cap = 0;
    uint64_t seen[LDCACHE_DIRS][2];
    int nseen = 0;
    char *save = NULL;
    for (char *dir = strtok_r(dirs, ":", &save); dir && nseen < LDCACHE_DIRS; dir = strtok_r(NULL, ":", &save)) {
        int fd = (int)cortex_libc_syscall(SYS_openat, AT_FDCWD, dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) continue;
        struct stat st;
        int known = ow_real_fstat(fd, &st) != 0;
        for (int i = 0; i < nseen && !known; i++) known = seen[i][0] == (uint64_t)st.st_dev && seen[i][1] == (uint64_t)st.st_ino;
        DIR *d = known ? NULL : fdopendir(fd); // /lib is /usr/lib: each directory once
        if (!d) {
            cortex_libc_syscall(SYS_close, fd);
            continue;
        }
        seen[nseen][0] = (uint64_t)st.st_dev;
        seen[nseen][1] = (uint64_t)st.st_ino;
        const int order = nseen++;
        const char *logical = rootfs_prefix_len(dir) > 0 ? dir + rootfs_prefix_len(dir) : dir;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const char *so = strstr(e->d_name, ".so");
            if (!so || (so[3] != '\0' && so[3] != '.')) continue;
            if (strncmp(e->d_name, "lib", 3) != 0 && strncmp(e->d_name, "ld-", 3) != 0) continue;
            int lib = (int)cortex_libc_syscall(SYS_openat, fd, e->d_name, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
            if (lib < 0) continue;
            unsigned char hdr[64];
            char soname[256];
            uint16_t em = 0;
            ssize_t got = pread(lib, hdr, sizeof(hdr), 0);
            if (got >= 20) memcpy(&em, hdr + 18, 2);
            int is_lib = got >= 52 && memcmp(hdr, "\177ELF", 4) == 0 && hdr[4] == elf_class && em == machine;
            int has_soname = is_lib && elf_read_soname(lib, hdr, got, soname, sizeof(soname));
            cortex_libc_syscall(SYS_close, lib);
            if (!is_lib) continue;
            // The name of the file when it is what a program asks for: the soname, or what the
            // compiler looks for (*.so). libz.so.1.3.1 itself is listed as libz.so.1, by its link.
            if (has_soname && strcmp(soname, e->d_name) != 0 && so[3] != '\0') continue;
            if (count == cap) {
                size_t new_cap = cap ? cap * 2 : 512;
                struct ldcache_entry *grown = (struct ldcache_entry *)realloc(list, new_cap * sizeof(*list));
                if (!grown) break;
                list = grown;
                cap = new_cap;
            }
            list[count].name = strdup(e->d_name);
            list[count].dir = logical;
            list[count].order = order;
            if (list[count].name) count++;
        }
        closedir(d);
    }
    if (count > 0) qsort(list, count, sizeof(*list), ldcache_entry_cmp);
    char out[8192];
    size_t len = (size_t)snprintf(out, sizeof(out), "%zu libs found in cache `/etc/ld.so.cache'\n", count);
    for (size_t i = 0; i < count; i++) {
        size_t need = strlen(list[i].name) * 2 + strlen(list[i].dir) + sizeof(kind) + 16;
        if (need > sizeof(out)) continue;
        if (len + need > sizeof(out)) {
            ldcache_write(out, len);
            len = 0;
        }
        len += (size_t)snprintf(out + len, sizeof(out) - len, "\t%s (%s) => %s/%s\n", list[i].name, kind, list[i].dir, list[i].name);
    }
    ldcache_write(out, len);
    // The process ends next: what was allocated goes with it
}

// The ld.so.conf directories into out (':'-separated, "" when there are none). Uses the copy of an
// earlier call while the files have not changed: the parent finds it when it first forks, and its
// children only compare the three times. Never waits for the lock: a child forked while another
// thread held it reads the files itself.
static void ldconf_dirs(char *out, size_t outsz) {
    if (!out || outsz == 0) return;
    out[0] = '\0';
    if (g_cortex_root[0] == '\0') return;
    struct ldconf_sig sig;
    ldconf_signature(&sig);
    if (sig.t[0] == 0 && sig.t[1] == 0) return; // neither ld.so.conf nor ld.so.conf.d
    if (pthread_mutex_trylock(&g_ldconf_lock) != 0) {
        ldconf_parse(out, outsz);
        return;
    }
    if (!g_ldconf.valid || memcmp(&g_ldconf.sig, &sig, sizeof(sig)) != 0 || strcmp(g_ldconf.root, g_cortex_root) != 0) {
        // a system set up before the list of the libraries' RUNPATH existed, or one without it
        if (runpath_conf_missing()) {
            runpath_conf_refresh();
            ldconf_signature(&sig);
        }
        ldconf_parse(g_ldconf.dirs, sizeof(g_ldconf.dirs));
        g_ldconf.sig = sig;
        snprintf(g_ldconf.root, sizeof(g_ldconf.root), "%s", g_cortex_root);
        g_ldconf.valid = 1;
    }
    snprintf(out, outsz, "%s", g_ldconf.dirs);
    pthread_mutex_unlock(&g_ldconf_lock);
}

// The --library-path ld.so is given for the rootfs program `exe`, in the order ld.so searches on
// Linux: the program's RPATH, the caller's LD_LIBRARY_PATH (the rootfs paths in it mapped), its
// RUNPATH, the directories of /etc/ld.so.conf (ld.so's cache), and the rootfs defaults last. Cortex's
// shells export the defaults in LD_LIBRARY_PATH too, where Linux has none; when there is anything to
// put before them they move to the end, so that a library the program keeps for itself wins over
// one of the same name in /usr/lib. Runs after the hook's setup, so the
// rewrites are those of rewrite_path().
static void build_ld_library_path(char *const envp[], const char *runpath, int is_rpath, const char *exe,
                                  char *out_buf, size_t out_size) {
    if (!out_buf || out_size == 0) return;
    out_buf[0] = '\0';

    const char *caller_ld = NULL;
    if (envp) {
        for (int i = 0; envp[i] != NULL; i++) {
            if (envp[i][0] == 'L' && strncmp(envp[i], "LD_LIBRARY_PATH=", 16) == 0) {
                caller_ld = envp[i] + 16;
                break;
            }
        }
    }
    if (!caller_ld) {
        caller_ld = getenv("LD_LIBRARY_PATH");
    }
    int has_runpath = runpath && runpath[0];
    char conf[PATH_MAX * 2];
    ldconf_dirs(conf, sizeof(conf));
    // The rootfs defaults that Cortex's shells export in LD_LIBRARY_PATH go to the end, after the
    // program's and ld.so.conf's own directories, as on Linux (where LD_LIBRARY_PATH has none of them)
    int move_defaults = has_runpath || conf[0] != '\0';

    size_t used = 0;
    if (has_runpath && is_rpath) used = append_runpath_dirs(out_buf, out_size, used, runpath, exe);

    // The caller's directories (those inside the rootfs rewritten), written straight into out_buf:
    // this runs in nearly every child a shell forks, where two 8 KB copies of the list on the stack
    // were pages more to copy before the exec.
    size_t cap = used + PATH_MAX * 2 < out_size ? used + PATH_MAX * 2 : out_size; // the caller's part, as before
    for (const char *p = caller_ld; p && *p;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > 0 && len < PATH_MAX) {
            char tok[PATH_MAX];
            memcpy(tok, p, len);
            tok[len] = '\0';
            char rw_buf[PATH_MAX];
            const char *rw = (tok[0] == '/') ? rewrite_path_in_root(tok, rw_buf, sizeof(rw_buf)) : tok;
            size_t rw_len = strlen(rw);
            size_t need = (used > 0 ? 1 : 0) + rw_len;
            if (move_defaults && is_rootfs_default_lib_dir(rw, rw_len)) {
                // after the program's own directories, with the other defaults
            } else if (used + need < cap) {
                if (used > 0) out_buf[used++] = ':';
                memcpy(out_buf + used, rw, rw_len);
                used += rw_len;
                out_buf[used] = '\0';
            }
        }
        if (!end) break;
        p = end + 1;
    }
    if (has_runpath && !is_rpath) used = append_runpath_dirs(out_buf, out_size, used, runpath, exe);
    // ld.so.conf, as ld.so's cache: after LD_LIBRARY_PATH and RUNPATH, before the default directories
    for (const char *p = conf; *p;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        used = append_lib_dir(out_buf, out_size, used, p, len);
        if (!end) break;
        p = end + 1;
    }
    append_rootfs_lib_dirs_missing_from(out_buf, out_size, used, used > 0, out_buf);
}

// fstat() without the hook's stat emulation: the probe wants the mode bits only, and the
// emulation would map the hard link table and look up the app's ids in a child that is about to
// exec (new pages there, each a copy-on-write fault). Resolved by prepare_exec_in_parent() when the
// process forks, so that its children find it set.
static int (*g_probe_fstat)(int, struct stat *) = NULL;

static int probe_fstat(int fd, struct stat *st) {
    int (*f)(int, struct stat *) = __atomic_load_n(&g_probe_fstat, __ATOMIC_RELAXED);
    if (!f) {
        f = (int (*)(int, struct stat *))cortex_next((void *)fstat, "fstat");
        if (!f) return fstat(fd, st);
        __atomic_store_n(&g_probe_fstat, f, __ATOMIC_RELAXED);
    }
    return f(fd, st);
}

static void probe_exec_file(const char *path, struct exec_probe *p) {
    p->hdr[0] = '\0';
    p->n = -1;
    p->is_elf = 0;
    p->is_dynamic = 0;
    p->android_interp = 0;
    p->e_machine = 0;
    p->mode = 0;
    p->runpath[0] = '\0';
    p->runpath_is_rpath = 0;
    if (!path || path[0] == '\0') return;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, p->hdr, sizeof(p->hdr) - 1);
    p->n = n;
    p->hdr[n > 0 ? n : 0] = '\0';
    const unsigned char *h = (const unsigned char *)p->hdr;
    if (n >= 4 && h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F') {
        p->is_elf = 1;
        if (n >= 20) p->e_machine = (uint16_t)(h[18] | (h[19] << 8));
        int dynamic = elf_interp_in_buffer(h, n);
        if (dynamic < 0) dynamic = check_elf_dynamic(fd, h, n);
        p->is_dynamic = dynamic;
        if (dynamic && p->e_machine == 183 /* EM_AARCH64 */) p->android_interp = elf_interp_is_android(fd, h, n);
        if (dynamic && !p->android_interp) p->runpath_is_rpath = elf_read_runpath(fd, h, n, p->runpath, sizeof(p->runpath)) == 2;
        struct stat st;
        if (dynamic && probe_fstat(fd, &st) == 0) p->mode = st.st_mode;
    }
    close(fd);
}

// A file the kernel refuses with ENOEXEC: a regular file with an execute bit that is neither a program
// (ELF) nor a "#!" script, an empty one or a script without its "#!" line. Handed to the kernel it
// fails with EACCES, as every file of the app's storage does, and execvp() (Perl's exec, IPC::Open2,
// apt's debconf scripts), bash and Python's os.execv() run /bin/sh on the file, or fall back to the
// shell, only when they get ENOEXEC (#117). `probe` is of `path`. The mode is looked at, not access():
// where the file system forbids executing (the answer is EACCES for every file) it is the same.
static int exec_format_unknown(const char *path, const struct exec_probe *probe) {
    if (probe->is_elf || probe->n < 0) return 0; // a program, or a file that cannot be read: the kernel's answer
    if (probe->n >= 2 && probe->hdr[0] == '#' && probe->hdr[1] == '!') return 0;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    return (st.st_mode & 0111) != 0; // without an execute bit: EACCES, as the kernel says
}

static int is_ld_linux(const char *path) {
    if (!path) return 0;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    return (strncmp(base, "ld-linux", 8) == 0 || strncmp(base, "ld-2.", 5) == 0);
}

// Splits a "#!" line (NUL-terminated `hdr`, modified in place) into the interpreter and its
// optional argument, the way execve() always has.
static void parse_shebang(char *hdr, char **interp, char **interp_arg) {
    char *newline = strchr(hdr, '\n');
    if (newline) *newline = '\0';
    // Spaces and tabs at the end of the line are not part of the argument, as the kernel takes
    // them; nor is the CR of a script saved with Windows line ends ("/bin/sh\r" was looked for)
    size_t len = strlen(hdr);
    while (len > 2 && (hdr[len - 1] == ' ' || hdr[len - 1] == '\t' || hdr[len - 1] == '\r')) hdr[--len] = '\0';
    char *p = hdr + 2;
    while (*p == ' ' || *p == '\t') p++;
    // the interpreter ends at a space or a tab ("#!/usr/bin/env\tpython3")
    char *arg = p + strcspn(p, " \t");
    if (*arg) {
        *arg = '\0';
        arg++;
        while (*arg == ' ' || *arg == '\t') arg++;
        if (!*arg) arg = NULL;
    } else {
        arg = NULL;
    }
    *interp = p;
    *interp_arg = arg;
}

// Interpreters outside the rootfs (Android's /system/bin/sh) run with Android's environment.
static int is_host_interpreter(const char *interp) {
    return strncmp(interp, "/system", 7) == 0 ||
           (g_cortex_root[0] != '\0' && strncmp(interp, g_cortex_root, g_cortex_root_len) != 0);
}

// argv for running `script` with its interpreter: interp [arg] script args... (the script's own
// argv[0] is dropped, as the kernel does). free() the result.
static int is_in_cortex_root(const char *path) {
    return path && g_cortex_root_len > 0 &&
           strncmp(path, g_cortex_root, g_cortex_root_len) == 0 &&
           (path[g_cortex_root_len] == '/' || path[g_cortex_root_len] == '\0');
}

static const char *strip_cortex_root(const char *path) {
    if (!is_in_cortex_root(path)) return path;
    const char *stripped = path + g_cortex_root_len;
    return stripped[0] != '\0' ? stripped : "/";
}

// Scripts interpreted inside Ubuntu must receive the Ubuntu-visible path rather than the
// Android backing path ($CORTEX_ROOT/...), so symlinks and ESM module URLs do not leak it (#81).
static const char *script_arg_path_for(const char *caller_path, const char *target, int is_host, int target_is_link) {
    if (is_host) return target;
    if (is_in_cortex_root(target)) {
        if (caller_path && caller_path[0] != '/' && !target_is_link) {
            return caller_path;
        }
        return strip_cortex_root(target);
    }
    if (caller_path && caller_path[0] != '/') return caller_path;
    return target;
}

static char **build_script_argv(const char *interp, const char *interp_arg, const char *script, char *const argv[]) {
    int argc = 0;
    while (argv && argv[argc]) argc++;
    int has_arg = (interp_arg && *interp_arg) ? 1 : 0;
    char **v = (char **)calloc(argc + has_arg + 3, sizeof(char *));
    if (!v) return NULL;
    int n = 0;
    v[n++] = (char *)interp;
    if (has_arg) v[n++] = (char *)interp_arg;
    v[n++] = (char *)script;
    for (int i = 1; i < argc; i++) v[n++] = argv[i];
    v[n] = NULL;
    return v;
}

// argv for "ld.so [--preload hook] --library-path dirs --argv0 name program args...".
// free() the result; the strings stay owned by the caller.
static char **build_ldso_argv(const char *ld_so, const char *hook, const char *lib_path,
                              const char *program, const char *prog_name, char *const argv[]) {
    int argc = 0;
    while (argv && argv[argc]) argc++;
    char **v = (char **)calloc(argc + 16, sizeof(char *));
    if (!v) return NULL;
    int n = 0;
    v[n++] = (char *)ld_so;
    if (hook) {
        v[n++] = (char *)"--preload";
        v[n++] = (char *)hook;
    }
    v[n++] = (char *)"--library-path";
    v[n++] = (char *)lib_path;
    v[n++] = (char *)"--argv0";
    v[n++] = (char *)((argc > 0 && argv[0]) ? argv[0] : prog_name);
    v[n++] = (char *)program;
    for (int i = 1; i < argc; i++) v[n++] = argv[i];
    v[n] = NULL;
    return v;
}

// POSIX_SPAWN_RESETIDS makes glibc's spawn child call setresuid() and setresgid() after it has reset
// every signal handler to its default, which includes the SIGSYS handler that emulates the calls
// Android's seccomp filter blocks, so the child died of SIGSYS (GNU make asks for the flag on every
// command it starts). Cortex shows one fixed user id and never runs set-user-id programs: there is
// no id to reset, so the flag is left out and everything else is passed on.
static const posix_spawnattr_t *spawn_attr_for_android(const posix_spawnattr_t *attrp, posix_spawnattr_t *copy) {
    short flags = 0;
    if (!attrp || posix_spawnattr_getflags(attrp, &flags) != 0 || !(flags & POSIX_SPAWN_RESETIDS)) return attrp;
    memcpy(copy, attrp, sizeof(*copy));
    posix_spawnattr_setflags(copy, (short)(flags & ~POSIX_SPAWN_RESETIDS));
    return copy;
}
