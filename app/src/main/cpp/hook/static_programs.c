// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Statically linked programs: their seccomp-blocked system calls are patched before they run, and
// where they start other programs is kept for libcortex-exec.so (exec_sites.h).

#include "../exec_sites.h"

// ---- Static programs ----------------------------------------------------------------------
// A statically linked program (gcc -static) carries its own copy of glibc, whose system calls the
// preloaded hook never sees. The ones Android's seccomp filter answers with SIGSYS therefore kill it:
// set_robust_list at start-up, clone3 for every thread, rseq, and the others the hook's SIGSYS
// handler catches for dynamic programs. Before such a program runs, Cortex patches those call sites
// in its file to what that handler answers (0 for set_robust_list and the set*id family, which
// libcortex-exec.so then answers for real, -ENOSYS, which glibc falls back from, for the rest), as scripts/patch-bootstrap-ld.py does to the rootfs
// ld.so and libc at build time. The scanning is a pure function over a buffer (seccomp_patch.h), so
// tests/native can check it against the script.
#include "seccomp_patch.h"

// Reads the program headers of an ELF file into `ph` (as 64-bit fields); returns their number, or -1.
struct cortex_phdr { uint32_t type, flags; uint64_t offset, filesz, vaddr; };
static int read_elf_phdrs(int fd, uint16_t *machine, struct cortex_phdr *ph, int max) {
    unsigned char eh[64];
    if (pread(fd, eh, sizeof(eh), 0) < 52 || memcmp(eh, "\x7f" "ELF", 4) != 0 || eh[5] != 1) return -1;
    int is64 = eh[4] == 2;
    uint64_t phoff = is64 ? ((uint64_t)rd32(eh + 32) | ((uint64_t)rd32(eh + 36) << 32)) : rd32(eh + 28);
    uint16_t phentsize = rd16(eh + (is64 ? 54 : 42));
    uint16_t phnum = rd16(eh + (is64 ? 56 : 44));
    *machine = rd16(eh + 18);
    if (phentsize < (is64 ? 56 : 32) || phnum == 0 || phnum > max) return -1;
    for (int i = 0; i < phnum; i++) {
        unsigned char e[64];
        if (pread(fd, e, phentsize < sizeof(e) ? phentsize : sizeof(e), (off_t)(phoff + (uint64_t)i * phentsize)) < (is64 ? 56 : 32)) return -1;
        ph[i].type = rd32(e);
        if (is64) {
            ph[i].flags = rd32(e + 4);
            ph[i].offset = (uint64_t)rd32(e + 8) | ((uint64_t)rd32(e + 12) << 32);
            ph[i].vaddr = (uint64_t)rd32(e + 16) | ((uint64_t)rd32(e + 20) << 32);
            ph[i].filesz = (uint64_t)rd32(e + 32) | ((uint64_t)rd32(e + 36) << 32);
        } else {
            ph[i].offset = rd32(e + 4);
            ph[i].vaddr = rd32(e + 8);
            ph[i].filesz = rd32(e + 16);
            ph[i].flags = rd32(e + 24);
        }
    }
    return phnum;
}

// Whether the ELF has a Go build-ID note: Go programs make their own system calls and never these.
// A program linked by the system's linker (cgo) has it after the GNU notes, in the same segment.
static int elf_is_go(int fd, const struct cortex_phdr *ph, int n) {
    for (int i = 0; i < n; i++) {
        if (ph[i].type != 4 /* PT_NOTE */ || ph[i].filesz < 16) continue;
        unsigned char notes[1024];
        size_t len = ph[i].filesz < sizeof(notes) ? (size_t)ph[i].filesz : sizeof(notes);
        ssize_t got = pread(fd, notes, len, (off_t)ph[i].offset);
        if (got < 16) continue;
        for (size_t at = 0; at + 16 <= (size_t)got;) {
            uint32_t namesz = rd32(notes + at), descsz = rd32(notes + at + 4);
            if ((namesz == 3 || namesz == 4) && memcmp(notes + at + 12, "Go\0", 3) == 0) return 1;
            if (namesz > 256 || descsz > 4096) break;
            at += 12 + ((namesz + 3) & ~3u) + ((descsz + 3) & ~3u);
        }
    }
    // A program linked without the build ID (Antigravity, #112) has no such note, but every Go
    // program has the build information that "go version" reads: it starts with a magic, at the
    // beginning of the data segment (after the dynamic section, in one that has it)
    enum { HEAD = 64 * 1024 };
    unsigned char *head = (unsigned char *)malloc(HEAD);
    if (!head) return 0;
    int found = 0;
    for (int i = 0; i < n && !found; i++) {
        if (ph[i].type != 1 /* PT_LOAD */ || !(ph[i].flags & 2u /* PF_W */) || ph[i].filesz < 32) continue;
        size_t len = ph[i].filesz < HEAD ? (size_t)ph[i].filesz : (size_t)HEAD;
        ssize_t got = pread(fd, head, len, (off_t)ph[i].offset);
        for (ssize_t at = 0; got >= 16 && at + 16 <= got && !found; at += 16) found = memcmp(head + at, "\xff Go buildinf:", 14) == 0;
    }
    free(head);
    return found;
}

#define CORTEX_STATIC_XATTR "user.cortex.seccomp"
#define CORTEX_STATIC_MAX_CODE (256u * 1024 * 1024)
// An AArch64 program is read this much at a time (Codex's code alone is 290 MB), and a little more,
// for a call whose "svc" is in the next piece
#define CORTEX_STATIC_CHUNK (8u * 1024 * 1024)
#define CORTEX_STATIC_OVERLAP (4u * (CORTEX_STATIC_WINDOW + 1))

#ifdef CORTEX_HAVE_GOSYS
static int prepare_go_program(int fd, const char *path, const struct stat *st);
static uint32_t go_blob_fingerprint(void);
static int go_disabled(void);
#endif

// What was done to a file is recorded with its size and time, with the rootfs and the runner (a Go
// program carries the paths of both: the runner's directory is another one after every update of the
// app, #102) and with the code Go programs are given (go_programs.c): a newer Cortex looks at the
// programs again. The number it starts with is raised when more programs can be handled than before.
static void static_marker(const struct stat *st, char *buf, size_t size) {
    unsigned fingerprint = 0;
    const char *off = "";
    const char *runner = "";
#ifdef CORTEX_HAVE_GOSYS
    fingerprint = go_blob_fingerprint();
    if (go_disabled()) off = " off";
    runner = g_exec_runner[0] != '\0' ? g_exec_runner : getenv("CORTEX_EXEC_RUNNER");
    if (!runner || runner[0] != '/') runner = "";
#endif
    snprintf(buf, size, "6 %lld %lld.%09ld %08x %s%s%s%s", (long long)st->st_size, (long long)st->st_mtim.tv_sec,
             (long)st->st_mtim.tv_nsec, fingerprint, g_cortex_root, off, runner[0] ? " " : "", runner);
}

// Makes a static program safe to start (see above). Runs before every start of one, so a program
// already handled (marked by an extended attribute that holds its size and modification time) costs
// one fstat and one getxattr; without extended attributes it is scanned again each time. Returns the
// number of patched calls, 0 when there was nothing to do, -1 when the file could not be handled
// (it is then started as it is).
// go_only: leave the file alone unless it is an AArch64 Go program. That is for a program that asks for
// Android's linker (GOOS=android): it is started like the dynamic ones, but it makes its own system
// calls, so it gets the code of the static Go programs (#42).
static int prepare_static_program_ex(const char *path, int go_only) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    char marker[2 * PATH_MAX + 96], seen[2 * PATH_MAX + 96];
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    static_marker(&st, marker, sizeof(marker));
    ssize_t seen_len = fgetxattr(fd, CORTEX_STATIC_XATTR, seen, sizeof(seen) - 1);
    int patched_before = 0; // this very file, by a Cortex before the number was 6
    if (seen_len > 0) {
        seen[seen_len] = '\0';
        if (strcmp(seen, marker) == 0) {
            close(fd);
            return 0;
        }
        int number = 0;
        long long size = 0, sec = 0;
        patched_before = sscanf(seen, "%d %lld %lld.", &number, &size, &sec) == 3 && number < 6 &&
                         size == (long long)st.st_size && sec == (long long)st.st_mtim.tv_sec;
    }

    struct cortex_phdr ph[64];
    uint16_t machine = 0;
    int n = read_elf_phdrs(fd, &machine, ph, 64);
    if (go_only && !(n >= 0 && machine == EM_AARCH64 && elf_is_go(fd, ph, n))) {
        // Not a Go program: nothing to do, and next time one getxattr says so (every dynamic program
        // started comes here)
        if (n >= 0) fsetxattr(fd, CORTEX_STATIC_XATTR, marker, strlen(marker), 0);
        close(fd);
        return 0;
    }
    if (n < 0 || (machine != EM_AARCH64 && machine != EM_ARM) || elf_is_go(fd, ph, n)) {
        // A Go program has no C library for the hook to be loaded into: it gets code of its own
        int go_rc = 0;
#ifdef CORTEX_HAVE_GOSYS
        if (n >= 0 && machine == EM_AARCH64 && elf_is_go(fd, ph, n)) go_rc = prepare_go_program(fd, path, &st);
#endif
        if (n >= 0 && go_rc >= 0) {
            struct stat after;
            if (fstat(fd, &after) == 0) static_marker(&after, marker, sizeof(marker));
            fsetxattr(fd, CORTEX_STATIC_XATTR, marker, strlen(marker), 0);
        }
        close(fd);
        return n < 0 || go_rc < 0 ? -1 : 0;
    }

    int total = 0;
    int wfd = -1;
    int made_writable = 0;
    // Writes code[0, len) back at off: the file is opened for writing the first time (made writable
    // for that moment when it is read-only). ETXTBSY: the program is running right now, so it was
    // handled when it started.
#define STATIC_WRITE_BACK(code, len, off) do { \
        if (wfd < 0) { \
            wfd = open(path, O_WRONLY | O_CLOEXEC); \
            if (wfd < 0 && errno == EACCES && fchmod(fd, (st.st_mode | S_IWUSR) & 07777) == 0) { \
                made_writable = 1; \
                wfd = open(path, O_WRONLY | O_CLOEXEC); \
            } \
        } \
        if (wfd < 0 || pwrite(wfd, (code), (len), (off_t)(off)) != (ssize_t)(len)) total = -1; \
    } while (0)

    struct cortex_exec_sites sites;
    memset(&sites, 0, sizeof(sites));
    uint32_t nsites = 0, sites_found = 0;
    for (int i = 0; i < n && total >= 0; i++) {
        if (ph[i].type != 1 /* PT_LOAD */ || !(ph[i].flags & 1 /* PF_X */) || ph[i].filesz == 0) continue;
        if (ph[i].offset > (uint64_t)st.st_size || ph[i].filesz > (uint64_t)st.st_size - ph[i].offset) continue;
        if (machine == EM_AARCH64) {
            // A piece at a time, each read with the start of the next (a call across the two), and
            // written back whole when something in it was patched: the next piece is read after that
            unsigned char *code = (unsigned char *)malloc(CORTEX_STATIC_CHUNK + CORTEX_STATIC_OVERLAP);
            if (!code) continue;
            for (uint64_t at = 0; at < ph[i].filesz && total >= 0; at += CORTEX_STATIC_CHUNK) {
                uint64_t left = ph[i].filesz - at;
                size_t main_len = left < CORTEX_STATIC_CHUNK ? (size_t)left : CORTEX_STATIC_CHUNK;
                size_t len = left < CORTEX_STATIC_CHUNK + CORTEX_STATIC_OVERLAP ? (size_t)left
                                                                                  : CORTEX_STATIC_CHUNK + CORTEX_STATIC_OVERLAP;
                if (pread(fd, code, len, (off_t)(ph[i].offset + at)) != (ssize_t)len) break;
                size_t patched = a64_patch_seccomp_syscalls_lim(code, 0, main_len, len);
                if (patched_before) patched += a64_mark_id_calls(code, 0, main_len, len);
                sites_found += cxs_find_exec_sites(code, 0, main_len, len, ph[i].offset + at, ph[i].offset,
                                                   ph[i].vaddr, sites.site, &nsites, CORTEX_EXEC_SITES_MAX);
                if (patched > 0) {
                    STATIC_WRITE_BACK(code, len, ph[i].offset + at);
                    if (total >= 0) total += (int)patched;
                }
            }
            free(code);
            continue;
        }
        if (ph[i].filesz > CORTEX_STATIC_MAX_CODE) continue;
        size_t len = (size_t)ph[i].filesz;
        unsigned char *code = (unsigned char *)malloc(len);
        if (!code) continue;
        if (pread(fd, code, len, (off_t)ph[i].offset) != (ssize_t)len) {
            free(code);
            continue;
        }
        size_t patched = patch_seccomp_syscalls(code, 0, len, machine);
        if (patched > 0) {
            STATIC_WRITE_BACK(code, len, ph[i].offset);
            if (total >= 0) total += (int)patched;
        }
        free(code);
    }
#undef STATIC_WRITE_BACK
    if (wfd >= 0) {
        // Keep the times: make and friends must not see a rebuilt program.
        const struct timespec times[2] = { st.st_atim, st.st_mtim };
        futimens(wfd, times);
        close(wfd);
    }
    if (made_writable) fchmod(fd, st.st_mode & 07777);
    if (total >= 0) {
        struct stat after;
        if (fstat(fd, &after) == 0) {
            // Where it starts programs, for libcortex-exec.so: all of them or none (a call left out
            // would start programs the old way, which is worse than knowing it is not handled)
            if (machine == EM_AARCH64 && nsites > 0 && sites_found == nsites) {
                sites.magic = CORTEX_EXEC_SITES_MAGIC;
                sites.count = nsites;
                sites.size = (int64_t)after.st_size;
                sites.mtime_sec = (int64_t)after.st_mtim.tv_sec;
                sites.mtime_nsec = (int64_t)after.st_mtim.tv_nsec;
                fsetxattr(fd, CORTEX_EXEC_SITES_XATTR, &sites,
                          CORTEX_EXEC_SITES_HEAD + (size_t)nsites * sizeof(struct cortex_exec_site), 0);
            } else {
                fremovexattr(fd, CORTEX_EXEC_SITES_XATTR);
            }
            static_marker(&after, marker, sizeof(marker));
            fsetxattr(fd, CORTEX_STATIC_XATTR, marker, strlen(marker), 0);
        }
    }
    close(fd);
    return total;
}

static int prepare_static_program(const char *path) { return prepare_static_program_ex(path, 0); }
