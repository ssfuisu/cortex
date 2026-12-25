// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Programs that make system calls of their own ("svc #0" in their code, not the C library's
// functions): those made with Bun (bun itself, and the single files "bun build --compile" makes:
// opencode, Claude Code, oh-my-pi, ...: Zig's calls), and the Rust programs that use rustix (cargo,
// through the tempfile crate: "cargo add" wrote Cargo.toml with a rename of its own, #105). The hook
// does not see those calls: "/home/proj/README.md" was a path that did not exist for them. Bun's
// readFile, readdir, writeFile, Bun.file, import and require failed with ENOENT on any path of the
// rootfs spelled as Ubuntu spells it, the paths users type, the ones git prints and the ones in their
// configuration; "bun /home/.bun/bin/omp" did not find the script and ran "omp" as a command instead:
// the script again, until the arguments were too long for the kernel (E2BIG).
//
// When the hook is loaded into a program (AArch64), the "svc #0" of its own code that make a call
// with a path are changed, in memory, into branches to a few instructions each, which map the path
// into the rootfs as the hook does for C programs, make the call and go back. Only the pages with such
// an instruction become memory of the process's own; the rest stays the file's. Where they are is kept
// in an extended attribute of the program's file, with its size and time, so that a program is looked
// through once (most have none). Go's programs are left alone: their stacks are too small for this
// code, and they get code of their own (go_programs.c). CORTEX_RAW_PATHS=0 (or CORTEX_BUN_RAW_PATHS=0)
// leaves every program as it is.

#if defined(__aarch64__)

// The calls with a path that are mapped: the arguments that hold one (bit 0: x0, bit 1: x1, ...), and
// BUN_PATH_RESULT for those that answer with a path (getcwd, readlinkat), shown as the hook shows it
#define BUN_PATH_RESULT (1u << 8)
// And BUN_OWNER_RESULT for those that answer with a file's owner, shown as the hook shows it: a
// directory Bun made in /tmp and looked at again was root's, not the user's, and was refused (#109)
#define BUN_OWNER_RESULT (1u << 9)
// And BUN_ID_CALL for those that this library answers itself: who the program is (rustix asks the kernel
// with calls of its own: it said the app's Android user, #126), and chown(), which records the owner
#define BUN_ID_CALL (1u << 10)
static unsigned bun_path_args(long nr) {
    switch (nr) {
    case 148: // getresuid
    case 150: // getresgid
    case 158: // getgroups
    case 174: // getuid
    case 175: // geteuid
    case 176: // getgid
    case 177: // getegid
    case 55:  // fchown
        return BUN_ID_CALL;
    case 54:  // fchownat
        return (1u << 1) | BUN_ID_CALL;
    case 17:  // getcwd
        return BUN_PATH_RESULT;
    case 80:  // fstat
        return BUN_OWNER_RESULT;
    case 79:  // newfstatat
    case 291: // statx
        return (1u << 1) | BUN_OWNER_RESULT;
    case 78:  // readlinkat
        return (1u << 1) | BUN_PATH_RESULT;
    case 5:   // setxattr
    case 6:   // lsetxattr
    case 8:   // getxattr
    case 9:   // lgetxattr
    case 11:  // listxattr
    case 12:  // llistxattr
    case 14:  // removexattr
    case 15:  // lremovexattr
    case 43:  // statfs
    case 45:  // truncate
    case 49:  // chdir
    case 51:  // chroot
        return 1u << 0;
    case 27:  // inotify_add_watch
    case 33:  // mknodat
    case 34:  // mkdirat
    case 35:  // unlinkat
    case 48:  // faccessat
    case 53:  // fchmodat
    case 56:  // openat
    case 88:  // utimensat
    case 264: // name_to_handle_at
    case 437: // openat2
    case 439: // faccessat2
    case 452: // fchmodat2
        return 1u << 1;
    case 36:  // symlinkat: the link's contents are left as they are
        return 1u << 2;
    case 37:  // linkat
    case 38:  // renameat
    case 276: // renameat2
        return (1u << 1) | (1u << 3);
    default:
        return 0;
    }
}

// Set when some calls of the program's own code, or of a library's, could not be made to map paths:
// getcwd and readlinkat of the others then answer with the real paths, which all of them understand
// (else with the rootfs's paths, as the C library's functions do)
static int g_raw_patch_failed = 0;

static long bun_map_path_arg(long arg, char *buf, size_t bufsz) {
    const char *p = (const char *)arg;
    if (!p || p[0] != '/') return arg; // relative: the working directory is the real one already
    return (long)rewrite_path_in_root(p, buf, bufsz);
}

static long raw_id_call(long nr, long a0, long a1, long a2, long a3, long a4) {
    long r;
    switch (nr) {
    case 174: return (long)getuid();
    case 175: return (long)geteuid();
    case 176: return (long)getgid();
    case 177: return (long)getegid();
    case 148:
    case 150:
        if (!a0 || !a1 || !a2) return -EFAULT;
        return nr == 148 ? getresuid((uid_t *)a0, (uid_t *)a1, (uid_t *)a2) : getresgid((gid_t *)a0, (gid_t *)a1, (gid_t *)a2);
    case 158: r = getgroups((int)a0, (gid_t *)a1); break;
    case 55: r = fake_chown((int)a0, NULL, (uid_t)a1, (gid_t)a2, 0); break;
    case 54: {
        const char *path = (const char *)a1;
        if (!path) return -EFAULT;
        if (!path[0] && (a4 & AT_EMPTY_PATH)) path = NULL;
        r = fake_chown((int)a0, path, (uid_t)a2, (gid_t)a3, (int)a4 & AT_SYMLINK_NOFOLLOW);
        break;
    }
    default: return LONG_MIN;
    }
    return r < 0 ? -(long)errno : r;
}

// The call of a patched "svc #0" (from cortex_bun_slow, below), with its arguments and number as
// they were in x0-x5 and x8. Returns what the kernel returned, -errno on failure, as "svc" does.
__attribute__((visibility("hidden"), used)) long cortex_bun_raw_syscall(long a0, long a1, long a2, long a3, long a4,
                                                                        long a5, long nr) {
    char b0[PATH_MAX], b1[PATH_MAX];
    unsigned args = bun_path_args(nr);
    int saved_errno = errno;
    long link_path = a1;
    if ((args & ~BUN_OWNER_RESULT) && g_cortex_root_len > 0) {
        char *buf = b0;
        if (args & (1u << 0)) { a0 = bun_map_path_arg(a0, buf, PATH_MAX); buf = b1; }
        if (args & (1u << 1)) { a1 = bun_map_path_arg(a1, buf, PATH_MAX); buf = b1; }
        if (args & (1u << 2)) a2 = bun_map_path_arg(a2, buf, PATH_MAX);
        if (args & (1u << 3)) a3 = bun_map_path_arg(a3, b1, PATH_MAX);
    }
    if (args & BUN_ID_CALL) {
        long r = g_cortex_root_len > 0 ? raw_id_call(nr, a0, a1, a2, a3, a4) : LONG_MIN;
        errno = saved_errno;
        if (r != LONG_MIN) return r;
    }
    // A file made by a user's process is that user's, as the hook's functions record it
    int creates = g_cortex_root_len > 0 && (nr == 34 || nr == 33 || nr == 36 || (nr == 56 && (a2 & O_CREAT)));
    char links_buf[PATH_MAX];
    int links_gone = 0;
    dev_t links_dev = 0;
    ino_t links_ino = 0;
    if ((args & 3u) && g_cortex_root_len > 0 && hardlinks_maybe_any()) {
        // The other names of a file (shared_links.c)
        long a[6] = { a0, a1, a2, a3, a4, a5 }, done;
        if (hl_raw_before(nr, a, links_buf, &done)) {
            errno = saved_errno;
            return done;
        }
        a0 = a[0];
        a1 = a[1];
        links_gone = hl_raw_gone(nr, a, &links_dev, &links_ino);
    }
    int was_new = creates && (nr != 56 || ow_name_is_new((int)a0, (const char *)a1));
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory");
    long r = x0;
    if (r == 0 && links_gone) unregister_emulated_hardlink(links_dev, links_ino);
    if (!was_new && r >= 0 && (nr == 56 || nr == 437) && g_cortex_root_len > 0) r = hl_raw_after(nr, (long[]){ a0, a1, a2 }, r);
    if (was_new && r >= 0) {
        if (nr == 36) ow_record_new_at((int)a1, (const char *)a2, AT_SYMLINK_NOFOLLOW);
        else if (nr == 56) ow_record_new_at((int)r, NULL, 0);
        else ow_record_new_at((int)a0, (const char *)a1, AT_SYMLINK_NOFOLLOW);
    }
    if ((args & BUN_OWNER_RESULT) && r == 0 && g_cortex_root_len > 0) {
        if (nr == 80) {
            apply_stat_emulation_for((struct stat *)a1, home_fd_is((int)a0));
        } else if (nr == 79) {
            apply_stat_emulation_for((struct stat *)a2, path_is_home_at((int)a0, (const char *)a1));
        } else if (nr == 291 && a4) {
            struct statx *sx = (struct statx *)a4;
            ids_load_app();
            if ((sx->stx_mask & STATX_UID) && sx->stx_uid == (uint32_t)__atomic_load_n(&g_app_uid, __ATOMIC_RELAXED)) {
                int is_home = path_is_home_at((int)a0, (const char *)a1);
                uid_t uid = (uid_t)sx->stx_uid;
                gid_t gid = (gid_t)sx->stx_gid;
                present_owner_ex(&uid, (sx->stx_mask & STATX_GID) ? &gid : NULL,
                                 (uint64_t)makedev(sx->stx_dev_major, sx->stx_dev_minor), (uint64_t)sx->stx_ino,
                                 is_home ? 1000 : 0, is_home ? 1000 : 0);
                sx->stx_uid = (uint32_t)uid;
                sx->stx_gid = (uint32_t)gid;
            }
        }
    }
    if ((args & BUN_PATH_RESULT) && r > 0 && g_cortex_root_len > 0 && !__atomic_load_n(&g_raw_patch_failed, __ATOMIC_RELAXED) &&
        !cortex_bun_real_paths()) {
        if (nr == 78) {
            r = postprocess_readlink((const char *)link_path, (char *)a2, r, (size_t)a3);
        } else if (nr == 17) {
            // getcwd: the length with its NUL; the path of the rootfs as getcwd() gives it (fileops.c)
            char *cwd = (char *)a0;
            size_t rlen = rootfs_prefix_len(cwd);
            if (rlen > 0) {
                const char *sub = cwd + rlen;
                if (sub[0] == '\0') {
                    cwd[0] = '/';
                    cwd[1] = '\0';
                    r = 2;
                } else if (!is_android_host_path(sub)) {
                    size_t n = strlen(sub);
                    memmove(cwd, sub, n + 1);
                    r = (long)n + 1;
                }
            }
        }
    }
    errno = saved_errno;
    return r;
}

// Entered from the code put next to the program (cortex_patch_bun_syscalls) with x9 free (the site's stub keeps
// it) and the return address in x30. Keeps every register but x0: the code around a "svc" counts on
// them, the vector registers and the flags included.
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".type cortex_bun_slow, %function\n"
    "cortex_bun_slow:\n"
    "    sub sp, sp, #704\n"
    "    stp x1, x2, [sp, #0]\n"
    "    stp x3, x4, [sp, #16]\n"
    "    stp x5, x6, [sp, #32]\n"
    "    stp x7, x8, [sp, #48]\n"
    "    stp x10, x11, [sp, #64]\n"
    "    stp x12, x13, [sp, #80]\n"
    "    stp x14, x15, [sp, #96]\n"
    "    stp x16, x17, [sp, #112]\n"
    "    stp x18, x29, [sp, #128]\n"
    "    mrs x9, nzcv\n"
    "    stp x30, x9, [sp, #144]\n"
    "    mrs x9, fpsr\n"
    "    mrs x10, fpcr\n"
    "    stp x9, x10, [sp, #160]\n"
    "    stp q0, q1, [sp, #192]\n"
    "    stp q2, q3, [sp, #224]\n"
    "    stp q4, q5, [sp, #256]\n"
    "    stp q6, q7, [sp, #288]\n"
    "    stp q8, q9, [sp, #320]\n"
    "    stp q10, q11, [sp, #352]\n"
    "    stp q12, q13, [sp, #384]\n"
    "    stp q14, q15, [sp, #416]\n"
    "    stp q16, q17, [sp, #448]\n"
    "    stp q18, q19, [sp, #480]\n"
    "    stp q20, q21, [sp, #512]\n"
    "    stp q22, q23, [sp, #544]\n"
    "    stp q24, q25, [sp, #576]\n"
    "    stp q26, q27, [sp, #608]\n"
    "    stp q28, q29, [sp, #640]\n"
    "    stp q30, q31, [sp, #672]\n"
    "    mov x6, x8\n"
    "    bl cortex_bun_raw_syscall\n"
    "    ldp q0, q1, [sp, #192]\n"
    "    ldp q2, q3, [sp, #224]\n"
    "    ldp q4, q5, [sp, #256]\n"
    "    ldp q6, q7, [sp, #288]\n"
    "    ldp q8, q9, [sp, #320]\n"
    "    ldp q10, q11, [sp, #352]\n"
    "    ldp q12, q13, [sp, #384]\n"
    "    ldp q14, q15, [sp, #416]\n"
    "    ldp q16, q17, [sp, #448]\n"
    "    ldp q18, q19, [sp, #480]\n"
    "    ldp q20, q21, [sp, #512]\n"
    "    ldp q22, q23, [sp, #544]\n"
    "    ldp q24, q25, [sp, #576]\n"
    "    ldp q26, q27, [sp, #608]\n"
    "    ldp q28, q29, [sp, #640]\n"
    "    ldp q30, q31, [sp, #672]\n"
    "    ldp x9, x10, [sp, #160]\n"
    "    msr fpsr, x9\n"
    "    msr fpcr, x10\n"
    "    ldp x30, x9, [sp, #144]\n"
    "    msr nzcv, x9\n"
    "    ldp x1, x2, [sp, #0]\n"
    "    ldp x3, x4, [sp, #16]\n"
    "    ldp x5, x6, [sp, #32]\n"
    "    ldp x7, x8, [sp, #48]\n"
    "    ldp x10, x11, [sp, #64]\n"
    "    ldp x12, x13, [sp, #80]\n"
    "    ldp x14, x15, [sp, #96]\n"
    "    ldp x16, x17, [sp, #112]\n"
    "    ldp x18, x29, [sp, #128]\n"
    "    add sp, sp, #704\n"
    "    ret\n"
    ".size cortex_bun_slow, .-cortex_bun_slow\n");

extern char cortex_bun_slow[] __attribute__((visibility("hidden")));

#define BUN_MAX_SITES 20000
#define BUN_B_RANGE ((uintptr_t)128 << 20)

// The number of the call a "svc #0" at `a` makes: the "mov w8/x8, #nr" before it, when the last
// instruction before it with x8 for its first register is one (and is not far: a compiler may put what
// it can compute for the call in between), else -1. A wrong number does no harm: the code the call goes
// through looks at x8 itself.
static long bun_site_nr(uintptr_t a, uintptr_t start) {
    for (int k = 1; k <= 64 && a - 4 * (uintptr_t)k >= start; k++) {
        uint32_t w = *(const uint32_t *)(a - 4 * (uintptr_t)k);
        if ((w & 0x1fu) != 8) continue; // not to x8
        if ((w & 0x7fe0001fu) == 0x52800008u) return (long)((w >> 5) & 0xffffu); // movz w8/x8, #imm
        return -1;
    }
    return -1;
}

static int bun_near(uintptr_t from, uintptr_t to) {
    return (to >= from ? to - from : from - to) < BUN_B_RANGE - 4096;
}

static uint32_t bun_b(uintptr_t from, uintptr_t to, uint32_t op) {
    return op | (uint32_t)(((intptr_t)(to - from) >> 2) & 0x3ffffff);
}

#define BUN_MAX_RANGES 8
struct bun_image {
    uintptr_t lo, hi;     // the code: from its first to its last byte
    uintptr_t base, end;  // all of the program's segments
    int found;
    int go;               // it has Go's build-ID note
    // The code segments one by one: what lies between two of them is not always mapped (PHP's two,
    // with a hole the loader leaves without access: looking through it from lo to hi crashed, #110)
    int nranges;
    uintptr_t rlo[BUN_MAX_RANGES], rhi[BUN_MAX_RANGES];
};

static void bun_image_from(struct dl_phdr_info *info, struct bun_image *im) {
    im->lo = UINTPTR_MAX;
    im->base = UINTPTR_MAX;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) continue;
        uintptr_t s = info->dlpi_addr + ph->p_vaddr, e = s + ph->p_memsz;
        if (s < im->base) im->base = s;
        if (e > im->end) im->end = e;
        if (!(ph->p_flags & PF_X) || (ph->p_flags & PF_W)) continue;
        if (s < im->lo) im->lo = s;
        if (s + ph->p_filesz > im->hi) im->hi = s + ph->p_filesz;
        if (im->nranges < BUN_MAX_RANGES) {
            im->rlo[im->nranges] = (s + 3) & ~(uintptr_t)3;
            im->rhi[im->nranges] = s + ph->p_filesz;
            im->nranges++;
        } else {
            im->nranges = BUN_MAX_RANGES + 1; // too many to know: left alone
        }
    }
    // Go's note (after the GNU ones when the system's linker made the program: cgo), in memory when a
    // loaded segment holds it
    for (int i = 0; i < info->dlpi_phnum && !im->go; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_NOTE || ph->p_filesz < 16) continue;
        int loaded = 0;
        for (int j = 0; j < info->dlpi_phnum; j++) {
            const ElfW(Phdr) *l = &info->dlpi_phdr[j];
            if (l->p_type == PT_LOAD && ph->p_vaddr >= l->p_vaddr && ph->p_vaddr + ph->p_filesz <= l->p_vaddr + l->p_filesz) loaded = 1;
        }
        if (!loaded) continue;
        const unsigned char *n = (const unsigned char *)(info->dlpi_addr + ph->p_vaddr);
        for (size_t at = 0; at + 16 <= ph->p_filesz && at < 4096;) {
            uint32_t namesz, descsz;
            memcpy(&namesz, n + at, 4);
            memcpy(&descsz, n + at + 4, 4);
            if ((namesz == 3 || namesz == 4) && memcmp(n + at + 12, "Go\0", 3) == 0) {
                im->go = 1;
                break;
            }
            if (namesz > 256 || descsz > 4096) break;
            at += 12 + ((namesz + 3) & ~3u) + ((descsz + 3) & ~3u);
        }
    }
    im->found = im->lo < im->hi && im->nranges <= BUN_MAX_RANGES;
}

static int bun_image_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    bun_image_from(info, (struct bun_image *)data);
    return 1; // the first object is the program
}

// Memory for the stubs within a branch's reach of every site in [lo, hi): right below the program, or
// after it (the data of a single executable can be too long for that: opencode's is 100 MB)
static uintptr_t bun_stub_area(const struct bun_image *im, size_t size, size_t pagesz) {
    const uintptr_t step = (uintptr_t)1 << 20;
    for (int k = 0; k < 32; k++) {
        uintptr_t cand[2];
        cand[0] = im->base > (uintptr_t)k * step + size ? ((im->base - (uintptr_t)k * step - size) & ~(uintptr_t)(pagesz - 1)) : 0;
        cand[1] = ((im->end + pagesz - 1) & ~(uintptr_t)(pagesz - 1)) + (uintptr_t)k * step;
        for (int c = 0; c < 2; c++) {
            uintptr_t a = cand[c];
            if (a < 0x10000 || !bun_near(im->lo, a) || !bun_near(im->hi, a) || !bun_near(im->lo, a + size) ||
                !bun_near(im->hi, a + size))
                continue;
            void *m = mmap((void *)a, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (m == MAP_FAILED) continue;
            if ((uintptr_t)m == a) return a;
            munmap(m, size); // a kernel without MAP_FIXED_NOREPLACE put it elsewhere
        }
    }
    return 0;
}

// Replaces the page at `page` by a copy of its own with the words of the sites in it changed
static int bun_patch_page(uintptr_t page, size_t pagesz, const uintptr_t *sites, const uint32_t *words, size_t n) {
    void *copy = mmap(NULL, pagesz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (copy == MAP_FAILED) return 0;
    memcpy(copy, (const void *)page, pagesz);
    for (size_t i = 0; i < n; i++) *(uint32_t *)((uintptr_t)copy + (sites[i] - page)) = words[i];
    __builtin___clear_cache((char *)copy, (char *)copy + pagesz);
    if (mprotect(copy, pagesz, PROT_READ | PROT_EXEC) != 0 ||
        mremap(copy, pagesz, pagesz, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)page) == MAP_FAILED) {
        munmap(copy, pagesz);
        return 0;
    }
    __builtin___clear_cache((char *)page, (char *)page + pagesz);
    return 1;
}

// Where the sites of a program are (see above): the extended attribute of its file
#define RAW_XATTR "user.cortex.rawsvc"
#define RAW_CACHE_MAX 640
#define RAW_CACHE_SCAN 0xffffffffu // too many to keep: looked for at every start
struct raw_cache {
    char magic[4];     // "CRS3": the calls handled (bun_path_args) and how sites are found
    uint32_t count;    // the sites, or RAW_CACHE_SCAN
    int64_t size, mtime_sec, mtime_nsec;
    uint32_t off[RAW_CACHE_MAX]; // each one's address minus the start of the code
};
#define RAW_CACHE_HEAD (sizeof(struct raw_cache) - RAW_CACHE_MAX * sizeof(uint32_t))

// The program's file, from the mapping that holds its code (/proc/self/maps)
static int raw_open_program(uintptr_t addr) {
    int mfd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (mfd < 0) return -1;
    char buf[8192 + PATH_MAX];
    size_t have = 0;
    int fd = -1, done = 0;
    while (!done) {
        ssize_t k = read(mfd, buf + have, sizeof(buf) - 1 - have);
        if (k <= 0) done = 1; else have += (size_t)k;
        buf[have] = '\0';
        char *line = buf, *nl;
        while ((nl = strchr(line, '\n')) != NULL || (done && *line)) {
            if (nl) *nl = '\0';
            unsigned long lo = 0, hi = 0;
            char *path = strchr(line, '/');
            if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && addr >= lo && addr < hi) {
                if (path) fd = open(path, O_RDONLY | O_CLOEXEC);
                done = 1;
                break;
            }
            if (!nl) { line += strlen(line); break; }
            line = nl + 1;
        }
        if (done) break;
        size_t rest = have - (size_t)(line - buf);
        memmove(buf, line, rest);
        have = rest;
        if (have >= sizeof(buf) - 1) have = 0; // a line longer than the buffer
    }
    close(mfd);
    return fd;
}

static int raw_is_site(uintptr_t a, uintptr_t start) {
    if (*(const uint32_t *)a != 0xd4000001u) return 0;
    long nr = bun_site_nr(a, start);
    return nr >= 0 && bun_path_args(nr);
}

// The start of the code segment that holds [a, a + 4), or 0
static uintptr_t raw_range_of(const struct bun_image *im, uintptr_t a) {
    for (int r = 0; r < im->nranges; r++)
        if (a >= im->rlo[r] && a + 4 <= im->rhi[r]) return im->rlo[r];
    return 0;
}

// Patches the sites of one loaded object (the program, or a library dlopen() brought in): 2 when every
// one of them was, 1 when it has none, 0 when some were not
static int raw_patch_image(const struct bun_image *imp) {
    struct bun_image im = *imp;
    size_t pagesz = (size_t)sysconf(_SC_PAGESIZE);
    if (pagesz < 4096 || (pagesz & (pagesz - 1))) return 0;
    uintptr_t start = (im.lo + 3) & ~(uintptr_t)3;

    // What the program's file says, when it is the file as it was looked through
    struct raw_cache *cache = mmap(NULL, sizeof(struct raw_cache), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (cache == MAP_FAILED) return 0;
    int fd = raw_open_program(start);
    struct stat st;
    int have_st = fd >= 0 && fstat(fd, &st) == 0;
    int cached = 0;
    if (have_st) {
        ssize_t n = fgetxattr(fd, RAW_XATTR, cache, sizeof(*cache));
        cached = n >= (ssize_t)RAW_CACHE_HEAD && memcmp(cache->magic, "CRS3", 4) == 0 && cache->size == (int64_t)st.st_size &&
                 cache->mtime_sec == (int64_t)st.st_mtim.tv_sec && cache->mtime_nsec == (int64_t)st.st_mtim.tv_nsec &&
                 (cache->count == RAW_CACHE_SCAN || (cache->count <= RAW_CACHE_MAX && n == (ssize_t)(RAW_CACHE_HEAD + cache->count * 4)));
    }
    if (cached && cache->count == 0) {
        if (fd >= 0) close(fd);
        munmap(cache, sizeof(*cache));
        return 1;
    }

    size_t nsites = 0;
    uintptr_t *sites = mmap(NULL, BUN_MAX_SITES * (sizeof(uintptr_t) + sizeof(uint32_t)), PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (sites == MAP_FAILED) {
        if (fd >= 0) close(fd);
        munmap(cache, sizeof(*cache));
        return 0;
    }
    uint32_t *words = (uint32_t *)(sites + BUN_MAX_SITES);
    int full = 0; // more than BUN_MAX_SITES: none is patched
    if (cached && cache->count != RAW_CACHE_SCAN) {
        for (uint32_t i = 0; i < cache->count; i++) {
            uintptr_t a = start + cache->off[i];
            uintptr_t rs = raw_range_of(&im, a);
            if ((a & 3) || !rs || !raw_is_site(a, rs)) {
                cached = 0; // not what was found: look again
                nsites = 0;
                break;
            }
            sites[nsites++] = a;
        }
    }
    if (!cached || cache->count == RAW_CACHE_SCAN) {
        nsites = 0;
        full = 0;
        for (int r = 0; r < im.nranges && !full; r++) {
            for (uintptr_t a = im.rlo[r]; a + 4 <= im.rhi[r]; a += 4) {
                if (!raw_is_site(a, im.rlo[r])) continue;
                if (nsites == BUN_MAX_SITES) { nsites = 0; full = 1; break; }
                sites[nsites++] = a;
            }
        }
    }
    if (!cached && have_st) {
        memcpy(cache->magic, "CRS3", 4);
        cache->size = (int64_t)st.st_size;
        cache->mtime_sec = (int64_t)st.st_mtim.tv_sec;
        cache->mtime_nsec = (int64_t)st.st_mtim.tv_nsec;
        cache->count = !full && nsites <= RAW_CACHE_MAX ? (uint32_t)nsites : RAW_CACHE_SCAN;
        for (size_t i = 0; i < nsites && i < RAW_CACHE_MAX; i++) cache->off[i] = (uint32_t)(sites[i] - start);
        size_t len = RAW_CACHE_HEAD + (cache->count == RAW_CACHE_SCAN ? 0 : cache->count * 4);
        fsetxattr(fd, RAW_XATTR, cache, len, 0); // a file of someone else's, or no extended attributes: next time again
    }
    if (fd >= 0) close(fd);
    munmap(cache, sizeof(*cache));

    // A stub per site: keep x9 and x30, go to the code below, take them back, go on after the "svc"
    //   stp x9, x30, [sp, #-16]! ; bl dispatch ; ldp x9, x30, [sp], #16 ; b site+4
    // dispatch: whether x8 is a call with a path (the bitmap; the flags are not touched), else the call
    //   lsr x9, x8, #9 ; cbnz x9, plain ; str x10, [sp, #-16]! ; lsr x9, x8, #6 ; adr x10, bitmap
    //   ldr x10, [x10, x9, lsl #3] ; lsrv x10, x10, x8 ; tbnz x10, #0, slow ; ldr x10, [sp], #16
    //   plain: svc #0 ; ret
    //   slow: ldr x10, [sp], #16 ; ldr x9, slow_addr ; br x9
    size_t size = (160 + nsites * 16 + pagesz - 1) & ~(pagesz - 1);
    if (nsites == 0) {
        munmap(sites, BUN_MAX_SITES * (sizeof(uintptr_t) + sizeof(uint32_t)));
        return !full; // none: all of them are (too many to keep: none is)
    }
    uintptr_t area = bun_stub_area(&im, size, pagesz);
    if (!area) {
        munmap(sites, BUN_MAX_SITES * (sizeof(uintptr_t) + sizeof(uint32_t)));
        return 0;
    }
    // The dispatch code at area (bitmap at area + 64, cortex_bun_slow's address at area + 144)
    static const uint32_t dispatch_code[14] = {
        0xd349fd09u, // lsr x9, x8, #9
        0xb5000109u, // cbnz x9, plain
        0xf81f0feau, // str x10, [sp, #-16]!
        0xd346fd09u, // lsr x9, x8, #6
        0x1000018au, // adr x10, bitmap
        0xf869794au, // ldr x10, [x10, x9, lsl #3]
        0x9ac8254au, // lsr x10, x10, x8
        0x3700008au, // tbnz w10, #0, slow
        0xf84107eau, // ldr x10, [sp], #16
        0xd4000001u, // plain: svc #0
        0xd65f03c0u, // ret
        0xf84107eau, // slow: ldr x10, [sp], #16
        0x58000309u, // ldr x9, slow_addr
        0xd61f0120u, // br x9
    };
    uintptr_t dispatch = area;
    memcpy((void *)area, dispatch_code, sizeof(dispatch_code));
    uint64_t *bitmap = (uint64_t *)(area + 64);
    for (long nr = 0; nr < 512; nr++)
        if (bun_path_args(nr)) bitmap[nr >> 6] |= (uint64_t)1 << (nr & 63);
    *(uint64_t *)(area + 144) = (uint64_t)(uintptr_t)cortex_bun_slow;
    uintptr_t s = area + 160;
    for (size_t i = 0; i < nsites; i++, s += 16) {
        uint32_t *st = (uint32_t *)s;
        st[0] = 0xa9bf7be9u; // stp x9, x30, [sp, #-16]!
        st[1] = bun_b(s + 4, dispatch, 0x94000000u);
        st[2] = 0xa8c17be9u; // ldp x9, x30, [sp], #16
        st[3] = bun_b(s + 12, sites[i] + 4, 0x14000000u);
        words[i] = bun_b(sites[i], s, 0x14000000u);
    }
    __builtin___clear_cache((char *)area, (char *)area + size);
    if (mprotect((void *)area, size, PROT_READ | PROT_EXEC) != 0) {
        munmap((void *)area, size);
        munmap(sites, BUN_MAX_SITES * (sizeof(uintptr_t) + sizeof(uint32_t)));
        return 0;
    }
    // Page by page: each one is whole at every moment, the old or the new
    int all = 1;
    for (size_t i = 0; i < nsites;) {
        uintptr_t page = sites[i] & ~(uintptr_t)(pagesz - 1);
        size_t j = i;
        while (j < nsites && (sites[j] & ~(uintptr_t)(pagesz - 1)) == page) j++;
        if (!bun_patch_page(page, pagesz, sites + i, words + i, j - i)) all = 0;
        i = j;
    }
    munmap(sites, BUN_MAX_SITES * (sizeof(uintptr_t) + sizeof(uint32_t)));
    return all ? 2 : 0;
}

// The objects looked at already (their program headers' address: one per loaded object)
#define RAW_MAX_SEEN 1024
static const void *g_raw_seen[RAW_MAX_SEEN];
static int g_raw_nseen = 0;
static int g_raw_enabled = 0;
static pthread_mutex_t g_raw_lock = PTHREAD_MUTEX_INITIALIZER;

static int raw_seen(const void *key) {
    for (int i = 0; i < g_raw_nseen; i++)
        if (g_raw_seen[i] == key) return 1;
    return 0;
}

static int raw_mark_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    (void)data;
    if (g_raw_nseen < RAW_MAX_SEEN && !raw_seen(info->dlpi_phdr)) g_raw_seen[g_raw_nseen++] = info->dlpi_phdr;
    return 0;
}

// The libraries a dlopen() brought in that may make calls of their own: not the C library's, the
// loader's or Cortex's (theirs are the functions the hook already sees), and not Android's vDSO
#define RAW_MAX_NEW 16
struct raw_new {
    int n;
    struct bun_image im[RAW_MAX_NEW];
};

static int raw_new_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    struct raw_new *nw = (struct raw_new *)data;
    if (raw_seen(info->dlpi_phdr) || g_raw_nseen >= RAW_MAX_SEEN) return 0;
    g_raw_seen[g_raw_nseen++] = info->dlpi_phdr;
    const char *name = info->dlpi_name;
    if (!name || name[0] != '/') return 0;
    const char *base = strrchr(name, '/') + 1;
    if (strncmp(base, "libc.so", 7) == 0 || strncmp(base, "ld-linux", 8) == 0 || strncmp(base, "libcortex-", 10) == 0 ||
        strncmp(base, "libpthread.so", 13) == 0 || strncmp(base, "libdl.so", 8) == 0 || strncmp(base, "libm.so", 7) == 0 ||
        strncmp(base, "librt.so", 8) == 0)
        return 0;
    if (nw->n < RAW_MAX_NEW) {
        struct bun_image *im = &nw->im[nw->n];
        memset(im, 0, sizeof(*im));
        bun_image_from(info, im);
        if (im->found && !im->go) nw->n++;
    }
    return 0;
}

// After a dlopen(): the system calls of the libraries it loaded map paths as the program's do. Native
// modules of Node and Bun are such libraries: Rolldown's (Vite 8) looks for the config file with a
// statx() of its own, and "/home/proj/vite.config.ts" was not found ("[UNRESOLVED_ENTRY] Cannot
// resolve entry module vite.config.ts", #109).
static void cortex_raw_syscalls_after_dlopen(void) {
    if (!__atomic_load_n(&g_raw_enabled, __ATOMIC_RELAXED)) return;
    struct raw_new *nw = mmap(NULL, sizeof(struct raw_new), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (nw == MAP_FAILED) return;
    nw->n = 0;
    int saved_errno = errno;
    pthread_mutex_lock(&g_raw_lock);
    dl_iterate_phdr(raw_new_cb, nw);
    for (int i = 0; i < nw->n; i++)
        if (!raw_patch_image(&nw->im[i])) __atomic_store_n(&g_raw_patch_failed, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_raw_lock);
    errno = saved_errno;
    munmap(nw, sizeof(struct raw_new));
}

static void cortex_patch_raw_syscalls(void) {
    const char *off = cortex_libc_getenv("CORTEX_RAW_PATHS");
    if (off && strcmp(off, "0") == 0) return;
    off = cortex_libc_getenv("CORTEX_BUN_RAW_PATHS");
    if (off && strcmp(off, "0") == 0) return;
    if (g_cortex_root_len == 0) return;
    // What is loaded now, the program's libraries, is left as it is; the program itself is looked at
    pthread_mutex_lock(&g_raw_lock);
    dl_iterate_phdr(raw_mark_cb, NULL);
    pthread_mutex_unlock(&g_raw_lock);
    __atomic_store_n(&g_raw_enabled, 1, __ATOMIC_RELAXED);
    struct bun_image im = { 0 };
    dl_iterate_phdr(bun_image_cb, &im);
    if (!im.found || im.go) return;
    // The program sees the rootfs's paths only when every call maps them; else it keeps the real ones,
    // which all of its calls understand (cortex_bun_real_paths())
    int done = raw_patch_image(&im);
    if (!done) {
        __atomic_store_n(&g_raw_patch_failed, 1, __ATOMIC_RELAXED);
        return;
    }
    // A program made with Bun sees the rootfs's paths once its calls were made to map them
    if (done == 2 && cortex_is_bun_program()) __atomic_store_n(&g_bun_syscalls_mapped, 1, __ATOMIC_RELAXED);
}

__attribute__((constructor(104))) static void cortex_raw_syscalls_init(void) {
    cortex_patch_raw_syscalls();
}

#endif
