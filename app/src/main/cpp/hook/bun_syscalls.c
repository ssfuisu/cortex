// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Programs made with Bun (bun itself, and the single files "bun build --compile" makes: opencode,
// Claude Code, oh-my-pi, ...) open, stat and check files with system calls of their own (Zig's
// "svc #0"), which the hook does not see: "/home/proj/README.md" was a path that did not exist for
// them. Their readFile, readdir, writeFile, Bun.file, import and require failed with ENOENT on any
// path of the rootfs spelled as Ubuntu spells it, the paths users type, the ones git prints and the
// ones in their configuration. "bun /home/.bun/bin/omp" did not find the script and ran "omp" as a
// command instead: the script again, until the arguments were too long for the kernel (E2BIG).
//
// When the hook is loaded into such a program (AArch64), the few hundred "svc #0" of its code that
// make a call with a path are changed, in memory, into branches to a few instructions each, which
// map the path into the rootfs as the hook does for C programs, make the call and go back. Only the
// pages with such an instruction become memory of the process's own; the rest stays the file's.
// CORTEX_BUN_RAW_PATHS=0 leaves the program as it is.

#if defined(__aarch64__)

// The calls with a path that are mapped: the arguments that hold one (bit 0: x0, bit 1: x1, ...), and
// BUN_PATH_RESULT for those that answer with a path (getcwd, readlinkat), shown as the hook shows it
#define BUN_PATH_RESULT (1u << 8)
static unsigned bun_path_args(long nr) {
    switch (nr) {
    case 17:  // getcwd
        return BUN_PATH_RESULT;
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
    case 54:  // fchownat
    case 56:  // openat
    case 79:  // newfstatat
    case 88:  // utimensat
    case 264: // name_to_handle_at
    case 291: // statx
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

static long bun_map_path_arg(long arg, char *buf, size_t bufsz) {
    const char *p = (const char *)arg;
    if (!p || p[0] != '/') return arg; // relative: the working directory is the real one already
    return (long)rewrite_path_in_root(p, buf, bufsz);
}

// The call of a patched "svc #0" (from cortex_bun_slow, below), with its arguments and number as
// they were in x0-x5 and x8. Returns what the kernel returned, -errno on failure, as "svc" does.
__attribute__((visibility("hidden"), used)) long cortex_bun_raw_syscall(long a0, long a1, long a2, long a3, long a4,
                                                                        long a5, long nr) {
    char b0[PATH_MAX], b1[PATH_MAX];
    unsigned args = bun_path_args(nr);
    int saved_errno = errno;
    long link_path = a1;
    if (args && g_cortex_root_len > 0) {
        char *buf = b0;
        if (args & (1u << 0)) { a0 = bun_map_path_arg(a0, buf, PATH_MAX); buf = b1; }
        if (args & (1u << 1)) { a1 = bun_map_path_arg(a1, buf, PATH_MAX); buf = b1; }
        if (args & (1u << 2)) a2 = bun_map_path_arg(a2, buf, PATH_MAX);
        if (args & (1u << 3)) a3 = bun_map_path_arg(a3, b1, PATH_MAX);
    }
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory");
    long r = x0;
    if ((args & BUN_PATH_RESULT) && r > 0 && g_cortex_root_len > 0 && __atomic_load_n(&g_bun_syscalls_mapped, __ATOMIC_RELAXED)) {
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
// instruction before it with x8 for its first register is one (and is not far), else -1
static long bun_site_nr(uintptr_t a, uintptr_t start) {
    for (int k = 1; k <= 8 && a - 4 * (uintptr_t)k >= start; k++) {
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

struct bun_image {
    uintptr_t lo, hi;     // the code: from its first to its last byte
    uintptr_t base, end;  // all of the program's segments
    int found;
};

static int bun_image_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    struct bun_image *im = (struct bun_image *)data;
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
    }
    im->found = im->lo < im->hi;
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

static void cortex_patch_bun_syscalls(void) {
    const char *off = cortex_libc_getenv("CORTEX_BUN_RAW_PATHS");
    if (off && strcmp(off, "0") == 0) return;
    if (g_cortex_root_len == 0 || !cortex_is_bun_program()) return;
    struct bun_image im = { 0 };
    dl_iterate_phdr(bun_image_cb, &im);
    if (!im.found) return;

    size_t pagesz = (size_t)sysconf(_SC_PAGESIZE);
    if (pagesz < 4096 || (pagesz & (pagesz - 1))) return;
    uintptr_t start = (im.lo + 3) & ~(uintptr_t)3;
    size_t nsites = 0;
    uintptr_t *sites = mmap(NULL, BUN_MAX_SITES * (sizeof(uintptr_t) + sizeof(uint32_t)), PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (sites == MAP_FAILED) return;
    uint32_t *words = (uint32_t *)(sites + BUN_MAX_SITES);
    for (uintptr_t a = start; a + 4 <= im.hi; a += 4) {
        if (*(const uint32_t *)a != 0xd4000001u) continue;
        long nr = bun_site_nr(a, start);
        if (nr < 0 || !bun_path_args(nr)) continue;
        if (nsites == BUN_MAX_SITES) { nsites = 0; break; }
        sites[nsites++] = a;
    }
    // A stub per site: keep x9 and x30, go to the code below, take them back, go on after the "svc"
    //   stp x9, x30, [sp, #-16]! ; bl dispatch ; ldp x9, x30, [sp], #16 ; b site+4
    // dispatch: whether x8 is a call with a path (the bitmap; the flags are not touched), else the call
    //   lsr x9, x8, #9 ; cbnz x9, plain ; str x10, [sp, #-16]! ; lsr x9, x8, #6 ; adr x10, bitmap
    //   ldr x10, [x10, x9, lsl #3] ; lsrv x10, x10, x8 ; tbnz x10, #0, slow ; ldr x10, [sp], #16
    //   plain: svc #0 ; ret
    //   slow: ldr x10, [sp], #16 ; ldr x9, slow_addr ; br x9
    size_t size = (160 + nsites * 16 + pagesz - 1) & ~(pagesz - 1);
    uintptr_t area = nsites ? bun_stub_area(&im, size, pagesz) : 0;
    if (!area) {
        munmap(sites, BUN_MAX_SITES * (sizeof(uintptr_t) + sizeof(uint32_t)));
        return;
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
        return;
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
    // The program sees the rootfs's paths only when every call maps them; else it keeps the real ones,
    // which all of its calls understand (cortex_bun_real_paths())
    if (all) __atomic_store_n(&g_bun_syscalls_mapped, 1, __ATOMIC_RELAXED);
    munmap(sites, BUN_MAX_SITES * (sizeof(uintptr_t) + sizeof(uint32_t)));
}

__attribute__((constructor(104))) static void cortex_bun_syscalls_init(void) {
    cortex_patch_bun_syscalls();
}

#endif
