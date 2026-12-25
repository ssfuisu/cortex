// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Static Go programs: they make their system calls themselves, so Ubuntu's paths mean nothing to
// them. The code of gosys/gosys.c is added to their file.

// ---- Static Go programs -------------------------------------------------------------------
// A Go program built without cgo (all of Ubuntu's, and the single files downloaded from a project's
// releases) has no C library: the preloaded hook is never loaded into it, so "/etc/resolv.conf" is
// a file of Android's that does not exist, and so is every program it starts. Go makes all of its
// system calls but a few of its runtime's in one assembly function, internal/runtime/syscall.
// Syscall6, which loads the number and the arguments from the stack and executes "svc #0".
//
// Before such a program (AArch64, Go 1.19 or newer) starts, Cortex changes its file in place, once:
//   - the code of gosys/gosys.c is put after the program's code, in the zero padding that the Go
//     linker leaves between its segments (the segment is made longer, and executable if it only
//     was readable),
//   - zero-filled memory for it is added to the end of the program's data segment,
//   - the "svc #0" of Syscall6 becomes a branch to a few instructions in that code, which call it
//     and go back to the instruction after the "svc".
// The code maps the paths of the calls into the rootfs, as the hook does for C programs, and starts
// the programs of the rootfs through the hook. The file keeps its size, its times and its mode;
// only the program headers, the padding and one instruction differ. (How long the padding is depends on
// the size of the code before it. In about one program of fifty none is long enough: the code goes to
// the end of the file then, as a segment of its own, go_own_segment.) The file is changed back and
// patched again when the code of a newer Cortex differs (the trailer says what to undo).

#ifdef CORTEX_HAVE_GOSYS

#define GO_MAX_PH 32
#define GO_MAX_PADDING 0x40000 // how much of the file between two segments is looked at for room for the code
#define GO_PF_X 1u
#define GO_PF_W 2u
#define GO_ET_EXEC 2
#define GO_ET_DYN 3
#define GO_PT_GNU_STACK 0x6474e551u
#define GO_FAR 1u         // gosys_trailer.reserved: the call site was connected the far way (go_connect)
#define GO_OWN_SEGMENT 2u // and: the code is a segment of its own at the end of the file (go_own_segment)

struct go_ph {
    uint32_t type, flags;
    uint64_t offset, vaddr, filesz, memsz;
    uint64_t pos; // where the entry is in the file
};

static uint64_t go_rd64(const unsigned char *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }
static void go_wr64(unsigned char *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

// The program headers of a 64-bit little-endian ELF; their number, or -1
static int go_read_phdrs(int fd, struct go_ph *ph, uint16_t *etype, uint16_t *machine) {
    unsigned char eh[64];
    if (pread(fd, eh, sizeof(eh), 0) != (ssize_t)sizeof(eh) || memcmp(eh, "\x7f" "ELF", 4) != 0 || eh[4] != 2 || eh[5] != 1)
        return -1;
    *etype = rd16(eh + 16);
    *machine = rd16(eh + 18);
    uint64_t phoff = go_rd64(eh + 32);
    uint16_t phentsize = rd16(eh + 54), phnum = rd16(eh + 56);
    if (phentsize != 56 || phnum == 0 || phnum > GO_MAX_PH) return -1;
    for (int i = 0; i < phnum; i++) {
        unsigned char e[56];
        uint64_t pos = phoff + (uint64_t)i * 56;
        if (pread(fd, e, sizeof(e), (off_t)pos) != (ssize_t)sizeof(e)) return -1;
        ph[i].type = rd32(e);
        ph[i].flags = rd32(e + 4);
        ph[i].offset = go_rd64(e + 8);
        ph[i].vaddr = go_rd64(e + 16);
        ph[i].filesz = go_rd64(e + 32);
        ph[i].memsz = go_rd64(e + 40);
        ph[i].pos = pos;
    }
    return phnum;
}

// The instructions of Syscall6 up to its system call: x8 and x0 to x5 loaded from the stack
// (ldr x8, [sp, #8]; ldr x0, [sp, #16] ... ldr x5, [sp, #56]), then "svc #0" and "cmn x0, #4095"
static const uint32_t k_go_syscall6[7] = {
    0xf94007e8u, 0xf9400be0u, 0xf9400fe1u, 0xf94013e2u, 0xf94017e3u, 0xf9401be4u, 0xf9401fe5u,
};
#define GO_SVC 0xd4000001u
#define GO_BR_X16 0xd61f0200u
#define GO_LDR_X4 0xf9401be4u // ldr x4, [sp, #48]
#define GO_LDR_X5 0xf9401fe5u // ldr x5, [sp, #56]
#define GO_CMN_X0_4095 0xb13ffc1fu

// Go asks who it is with a call of its own, syscall.rawSyscallNoError (os.Getuid, #126; and its copies
// in golang.org/x/sys/unix): three arguments loaded, three registers zeroed, the number loaded, "svc #0",
// two results stored. The five instructions from the first zero to the call become a jump to cxgo_noerr
// (gosys.c), which zeroes the registers itself, with where to come back in x17. Go's assembler wrote
// the zeros in two ways: the order of the first two new instructions tells which way it was.
#define GO_MAX_NOERR 8
#define GO_NOERR_WORDS 5
struct go_noerr {
    int64_t off;  // of the first of the five, in the file
    uint64_t v;   // its address
    int movz;     // the zeros are "movz xN, #0" (Go 1.19), else "mov xN, xzr"
};
struct go_noerrs {
    int n;
    struct go_noerr at[GO_MAX_NOERR];
};

static void go_noerr_words(int movz, uint32_t *w) {
    for (uint32_t k = 0; k < 3; k++) w[k] = (movz ? 0xd2800000u : 0xaa1f03e0u) | (3 + k); // mov x3..x5, #0
    w[3] = 0xf94007e8u;                                                                   // ldr x8, [sp, #8]
    w[4] = GO_SVC;
}

// What they become for the code at cave_v: "adr x17, <after>" and the load of the number (in the other
// order for the other zeros), adrp x16, add x16, br x16. 0 when the code is out of reach (4 GB).
static uint32_t go_adrp(uint32_t rd, uint64_t pc, uint64_t target, int *ok);
static int go_noerr_jump(const struct go_noerr *s, uint64_t cave_v, uint32_t *w) {
    uint64_t to = cave_v + GOSYS_NOERR_OFF;
    int ok = 1, adr = s->movz ? 1 : 0;
    w[adr] = 0x10000011u | (uint32_t)(GO_NOERR_WORDS - adr) << 5; // adr x17, #(words - adr) * 4
    w[1 - adr] = 0xf94007e8u;
    w[2] = go_adrp(16, s->v + 8, to, &ok);
    w[3] = 0x91000210u | ((uint32_t)(to & 0xfff) << 10);
    w[4] = GO_BR_X16;
    return ok;
}

// Whether the eight instructions at p are rawSyscallNoError's from its last argument on: 1 as Go made
// them, 2 with the jump; *movz as above
static int go_is_noerr(const unsigned char *p, int *movz) {
    if (rd32(p + 20) != 0xf90017e0u || rd32(p + 24) != 0xf9001be1u || rd32(p + 28) != 0xd65f03c0u) return 0; // str x0, str x1, ret
    uint32_t plain[GO_NOERR_WORDS];
    for (*movz = 0; *movz < 2; (*movz)++) {
        go_noerr_words(*movz, plain);
        int same = 1;
        for (int k = 0; k < GO_NOERR_WORDS && same; k++) same = rd32(p + 4 * k) == plain[k];
        if (same) return 1;
        int adr = *movz ? 1 : 0;
        if (rd32(p + 4 * adr) == (0x10000011u | (uint32_t)(GO_NOERR_WORDS - adr) << 5) && rd32(p + 4 * (1 - adr)) == 0xf94007e8u &&
            (rd32(p + 8) & 0x9f00001fu) == 0x90000010u && (rd32(p + 12) & 0xffc003ffu) == 0x91000210u && rd32(p + 16) == GO_BR_X16)
            return 2;
    }
    return 0;
}

// Where Syscall6 makes its call: the file offset of the instruction after the seven loads (the
// "svc #0", or the branch that replaced it). *found counts the places; the first is returned. And
// where the calls without an error are (above).
static int64_t go_find_syscall6(int fd, const struct go_ph *ph, int n, int *found, struct go_noerrs *noerrs) {
    int64_t first = -1;
    *found = 0;
    noerrs->n = 0;
    int64_t last = -1;
    enum { CHUNK = 1 << 20, KEEP = 44 }; // the longest of the two
    unsigned char *buf = (unsigned char *)malloc(CHUNK + KEEP);
    if (!buf) return -1;
    for (int i = 0; i < n; i++) {
        if (ph[i].type != 1 /* PT_LOAD */ || !(ph[i].flags & GO_PF_X) || ph[i].filesz == 0) continue;
        uint64_t pos = 0;
        while (pos < ph[i].filesz) {
            uint64_t want = ph[i].filesz - pos;
            if (want > CHUNK + KEEP) want = CHUNK + KEEP;
            ssize_t got = pread(fd, buf, (size_t)want, (off_t)(ph[i].offset + pos));
            if (got < 36) break;
            for (ssize_t o = 0; o + 36 <= got; o += 4) {
                if (rd32(buf + o) == 0xf9400be0u && o + 44 <= got && rd32(buf + o + 4) == 0xf9400fe1u &&
                    rd32(buf + o + 8) == 0xf94013e2u) { // ldr x0, [sp, #16]; ldr x1, [sp, #24]; ldr x2, [sp, #32]
                    int movz = 0;
                    if (go_is_noerr(buf + o + 12, &movz) && noerrs->n < GO_MAX_NOERR) {
                        uint64_t at = pos + (uint64_t)o + 12;
                        int seen = noerrs->n > 0 && noerrs->at[noerrs->n - 1].off == (int64_t)(ph[i].offset + at);
                        if (!seen) noerrs->at[noerrs->n++] = (struct go_noerr){ (int64_t)(ph[i].offset + at), ph[i].vaddr + at, movz };
                    }
                    continue;
                }
                if (rd32(buf + o) != k_go_syscall6[0]) continue;
                int same = 1;
                for (int k = 1; k < 5 && same; k++) same = rd32(buf + o + 4 * k) == k_go_syscall6[k];
                if (!same || rd32(buf + o + 32) != GO_CMN_X0_4095) continue;
                // The last two loads, or what a program too big for a branch has instead (go_connect)
                int plain = rd32(buf + o + 20) == k_go_syscall6[5] && rd32(buf + o + 24) == k_go_syscall6[6];
                int far = (rd32(buf + o + 20) & 0x9f00001fu) == 0x90000010u && (rd32(buf + o + 24) & 0xffc003ffu) == 0x91000210u &&
                          rd32(buf + o + 28) == GO_BR_X16;
                if (!plain && !far) continue;
                int64_t at = (int64_t)(ph[i].offset + pos + (uint64_t)o + 28);
                if (*found > 0 && at == last) continue; // in both chunks
                if (*found == 0) first = at;
                last = at;
                (*found)++;
            }
            if (pos + (uint64_t)got >= ph[i].filesz) break;
            pos += (uint64_t)got - (KEEP - 4); // the next chunk starts where the last place of this could begin: none is split
        }
    }
    free(buf);
    return first;
}

// "b <delta>" / "bl <delta>" for a distance in bytes, or 0 when it does not fit
static uint32_t go_branch(uint32_t base, int64_t delta) {
    if ((delta & 3) != 0 || delta >= (1LL << 27) || delta < -(1LL << 27)) return 0;
    return base | (uint32_t)((delta >> 2) & 0x3ffffff);
}

static uint64_t go_align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

static int go_pack_str(struct gosys_hdr *h, size_t *used, uint16_t *out_off, uint16_t *out_len,
                       const char *src, size_t len) {
    if (!src || len == 0) return 0;
    if (len > UINT16_MAX || *used + len + 1 > GOSYS_STRINGS_MAX) return -1;
    *out_off = (uint16_t)*used;
    *out_len = (uint16_t)len;
    memcpy(h->strings + *used, src, len);
    h->strings[*used + len] = '\0';
    *used += len + 1;
    return 0;
}

// The strings the added code needs, as they are now
static int go_make_header(struct gosys_hdr *h) {
    size_t str_used = 1; // offset 0 stays NUL so unset string fields safely read as ""
    if (g_cortex_root_len == 0 ||
        go_pack_str(h, &str_used, &h->root_off, &h->root_len, g_cortex_root, g_cortex_root_len) != 0) {
        return -1;
    }

    char buf[PATH_MAX];
    if (find_dynamic_linker_for_machine(g_cortex_root, EM_AARCH64, buf, sizeof(buf))) {
        go_pack_str(h, &str_used, &h->ldso_off, &h->ldso_len, buf, strlen(buf));
    }
    static const char *const hooks[] = { "/usr/lib/libcortex-hook.so", "/lib/libcortex-hook.so" };
    for (size_t i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++) {
        size_t n = cortex_append(buf, sizeof(buf), 0, g_cortex_root, g_cortex_root_len);
        n = cortex_append(buf, sizeof(buf), n, hooks[i], strlen(hooks[i]));
        if (n < sizeof(buf) && access(buf, F_OK) == 0) {
            go_pack_str(h, &str_used, &h->hook_off, &h->hook_len, buf, n);
            break;
        }
    }
    // The program that starts the others: bash, which can give them the argv[0] they are asked for
    static const char *const runners[] = { "/usr/bin/bash", "/bin/bash", "/usr/bin/env", "/bin/env" };
    for (size_t i = 0; i < sizeof(runners) / sizeof(runners[0]); i++) {
        size_t n = cortex_append(buf, sizeof(buf), 0, g_cortex_root, g_cortex_root_len);
        n = cortex_append(buf, sizeof(buf), n, runners[i], strlen(runners[i]));
        if (n < sizeof(buf) && access(buf, F_OK) == 0) {
            if (go_pack_str(h, &str_used, &h->runner_off, &h->runner_len, buf, n) == 0 && i < 2) {
                h->flags |= GOSYS_FLAG_RUNNER_IS_BASH;
            }
            break;
        }
    }
    // The directories the programs of an AArch64 rootfs load their libraries from
    static const int dirs[] = { 0, 1, 4, 5, 6 };
    size_t used = 0;
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        const char *d = k_rootfs_lib_dirs[dirs[i]];
        if (i > 0) used = cortex_append(buf, sizeof(buf), used, ":", 1);
        used = cortex_append(buf, sizeof(buf), used, g_cortex_root, g_cortex_root_len);
        used = cortex_append(buf, sizeof(buf), used, d, strlen(d));
    }
    if (used < sizeof(buf)) {
        go_pack_str(h, &str_used, &h->libs_off, &h->libs_len, buf, used);
    }
    const char *exec_runner = g_exec_runner[0] != '\0' ? g_exec_runner : getenv("CORTEX_EXEC_RUNNER");
    if (exec_runner && exec_runner[0] == '/') {
        go_pack_str(h, &str_used, &h->exec_runner_off, &h->exec_runner_len, exec_runner, strlen(exec_runner));
    }
    if (h->ldso_len == 0 || h->runner_len == 0) {
        h->runner_len = 0; // Ubuntu programs cannot be started
        h->runner_off = 0;
    }
    return 0;
}

static int go_pwrite_all(int fd, const void *buf, size_t len, uint64_t off) {
    return pwrite(fd, buf, len, (off_t)off) == (ssize_t)len ? 0 : -1;
}

static int go_open_for_write(int fd, const struct stat *st, const char *path, int *made_writable) {
    int wfd = open(path, O_WRONLY | O_CLOEXEC);
    if (wfd < 0 && errno == EACCES && fchmod(fd, (st->st_mode | S_IWUSR) & 07777) == 0) {
        *made_writable = 1;
        wfd = open(path, O_WRONLY | O_CLOEXEC);
    }
    return wfd; // ETXTBSY: the program is running right now, patched at its next start
}

// What connects the call site to the code. Near: the "svc #0" becomes a branch to the thunk, which
// calls the code and branches back (each within the 128 MB a branch reaches). Far: a program of
// 300 MB (Antigravity, #112) has its code further from the call than that. Then the three
// instructions up to and including the "svc" (ldr x4, ldr x5, svc) become "adrp x16 / add x16 / br x16"
// to the thunk (the page of it, which has a reach of 4 GB), which makes those two loads itself and goes
// back to the instruction after the call in the same way. x16 is the register Go and the linker keep
// for such jumps, and a call of the C library's does not need it.
struct go_conn {
    int far;
    uint32_t site[3];      // the words at the call site - 8, - 4 and itself (near: the last only)
    uint32_t to_entry;     // the thunk's "bl" of the code
    uint32_t back[3];      // the thunk's way back (near: the first only)
};

static uint32_t go_adrp(uint32_t rd, uint64_t pc, uint64_t target, int *ok) {
    int64_t pages = (int64_t)(target >> 12) - (int64_t)(pc >> 12);
    if (pages >= (1LL << 20) || pages < -(1LL << 20)) {
        *ok = 0;
        return 0;
    }
    return 0x90000000u | ((uint32_t)(pages & 3) << 29) | ((uint32_t)((pages >> 2) & 0x7ffff) << 5) | rd;
}

// The bytes of the added code for a given place: the code with its header (the strings, and where
// the scratch memory is), the instructions that connect the call site to it, and the trailer that
// says what was changed to put it there.
static void go_build_image(unsigned char *img, const struct gosys_hdr *strings, uint64_t cave_v, uint64_t scratch_v,
                           const struct go_conn *cn, const struct gosys_trailer *info) {
    memcpy(img, gosys_blob, GOSYS_BLOB_SIZE);
    struct gosys_hdr h = *strings;
    h.scratch_rel = (int64_t)scratch_v - (int64_t)cave_v;
    memcpy(img, &h, sizeof(h));
    unsigned char *th = img + GOSYS_THUNKS_OFF;
    if (!cn->far) {
        wr32(th + 0, 0xd10043ffu);  // sub  sp, sp, #16
        wr32(th + 4, 0xf90003feu);  // str  x30, [sp]
        wr32(th + 8, 0xaa0803e7u);  // mov  x7, x8        (the number is the eighth argument)
        wr32(th + 12, cn->to_entry); // bl   entry
        wr32(th + 16, 0xf94003feu); // ldr  x30, [sp]
        wr32(th + 20, 0x910043ffu); // add  sp, sp, #16
        wr32(th + 24, cn->back[0]); // b    <the instruction after the call>
    } else {
        wr32(th + 0, 0xd50324dfu);  // bti  jc            (reached by a "br")
        wr32(th + 4, GO_LDR_X4);    // the two loads the call site no longer makes
        wr32(th + 8, GO_LDR_X5);
        wr32(th + 12, 0xd10043ffu); // sub  sp, sp, #16
        wr32(th + 16, 0xf90003feu); // str  x30, [sp]
        wr32(th + 20, 0xaa0803e7u); // mov  x7, x8
        wr32(th + 24, cn->to_entry); // bl   entry
        wr32(th + 28, 0xf94003feu); // ldr  x30, [sp]
        wr32(th + 32, 0x910043ffu); // add  sp, sp, #16
        wr32(th + 36, cn->back[0]); // adrp x16, <the page of the instruction after the call>
        wr32(th + 40, cn->back[1]); // add  x16, x16, #<its place in the page>
        wr32(th + 44, cn->back[2]); // br   x16
    }
    struct gosys_trailer t;
    memcpy(&t, img + GOSYS_BLOB_SIZE - sizeof(t), sizeof(t));
    t.version = GOSYS_VERSION;
    t.total_size = GOSYS_BLOB_SIZE;
    t.text_orig_filesz = info->text_orig_filesz;
    t.text_orig_flags = info->text_orig_flags;
    t.rw_orig_memsz = info->rw_orig_memsz;
    t.text_index = info->text_index;
    t.rw_index = info->rw_index;
    t.site_file_off = info->site_file_off;
    t.reserved = info->reserved;
    t.reserved2 = info->reserved2;
    memcpy(img + GOSYS_BLOB_SIZE - sizeof(t), &t, sizeof(t));
}

// A short fingerprint of the added code, so that a program patched by an older Cortex is looked at
// again (the marker of a prepared program has it)
static uint32_t go_blob_fingerprint(void) {
    static uint32_t fp;
    if (fp == 0) {
        uint32_t h = 2166136261u;
        for (size_t i = 0; i < GOSYS_BLOB_SIZE; i++) h = (h ^ gosys_blob[i]) * 16777619u;
        fp = h ? h : 1;
    }
    return fp;
}

// Writes the program header of a segment of its own for the code (make), or the empty PT_GNU_STACK that
// was there before, with the flags and the alignment it had
static int go_write_own_header(int wfd, const struct go_ph *entry, int make, uint32_t old_flags, uint64_t old_align,
                               uint64_t off, uint64_t vaddr) {
    unsigned char e[56];
    memset(e, 0, sizeof(e));
    wr32(e, make ? 1u /* PT_LOAD */ : GO_PT_GNU_STACK);
    wr32(e + 4, make ? 4u /* PF_R */ | GO_PF_X : old_flags);
    if (make) {
        go_wr64(e + 8, off);
        go_wr64(e + 16, vaddr);
        go_wr64(e + 24, vaddr);
        go_wr64(e + 32, GOSYS_BLOB_SIZE);
        go_wr64(e + 40, GOSYS_BLOB_SIZE);
    }
    go_wr64(e + 48, make ? 0x10000u : old_align);
    return go_pwrite_all(wfd, e, sizeof(e), entry->pos);
}

// For a program with no padding that holds the code: the place of the code after the end of the file, and
// the entry of the program header table that can describe it. That is PT_GNU_STACK's, the only one that a
// program can do without: it says that the stack is not executable, which is what AArch64 has without it
// as well (the kernel, and glibc's ld.so). Segments have to be in the order of their addresses, so it
// has to come after all of them in the table, as linkers write it. The index of the entry, or -1.
static int go_own_segment(int fd, const struct go_ph *ph, int n, const struct stat *st, uint64_t mem_end,
                          uint64_t *cave_v, uint64_t *cave_off, uint64_t *align) {
    int own = -1;
    for (int i = 0; i < n; i++) {
        if (ph[i].type == GO_PT_GNU_STACK) own = i;
        else if (ph[i].type == 1 /* PT_LOAD */) own = -1;
    }
    if (own < 0) return -1;
    // Only an empty one, which can be put back from its flags and its alignment
    unsigned char e[56];
    if (pread(fd, e, sizeof(e), (off_t)ph[own].pos) != (ssize_t)sizeof(e)) return -1;
    for (int i = 8; i < 48; i++)
        if (e[i] != 0) return -1;
    *align = go_rd64(e + 48);
    *cave_off = go_align_up((uint64_t)st->st_size, 64);
    // Pages of its own behind the data segment, at the same place in a page as in the file
    *cave_v = go_align_up(mem_end, 0x10000) + 0x10000 + (*cave_off & 0xffff);
    return own;
}

// Gives the program its old segments and call back: the added code is zeroed (or cut off the end of the
// file), the data segment is shortened, the instruction is a "svc #0" again.
static int go_undo(int wfd, struct go_ph *ph, int cave_seg, const struct gosys_trailer *tr, int64_t site_off,
                   const struct go_noerrs *noerrs) {
    uint64_t cave_off = ph[cave_seg].offset + ph[cave_seg].filesz - tr->total_size;
    unsigned char word[4];
    for (int i = 0; i < noerrs->n; i++) {
        uint32_t w[GO_NOERR_WORDS];
        unsigned char b[GO_NOERR_WORDS * 4];
        go_noerr_words(noerrs->at[i].movz, w);
        for (int k = 0; k < GO_NOERR_WORDS; k++) wr32(b + 4 * k, w[k]);
        if (go_pwrite_all(wfd, b, sizeof(b), (uint64_t)noerrs->at[i].off) != 0) return -1;
    }
    if (tr->reserved & GO_FAR) {
        // A far connection took the two loads before the call as well
        unsigned char three[12];
        wr32(three, GO_LDR_X4);
        wr32(three + 4, GO_LDR_X5);
        wr32(three + 8, GO_SVC);
        if (go_pwrite_all(wfd, three, 12, (uint64_t)site_off - 8) != 0) return -1;
    } else {
        wr32(word, GO_SVC);
        if (go_pwrite_all(wfd, word, 4, (uint64_t)site_off) != 0) return -1;
    }
    if (tr->reserved & GO_OWN_SEGMENT) {
        if (go_write_own_header(wfd, &ph[cave_seg], 0, tr->text_orig_flags, tr->reserved2, 0, 0) != 0) return -1;
    } else {
        unsigned char sz[16];
        go_wr64(sz, tr->text_orig_filesz);
        go_wr64(sz + 8, tr->text_orig_filesz);
        if (go_pwrite_all(wfd, sz, 16, ph[cave_seg].pos + 32) != 0) return -1;
        wr32(word, tr->text_orig_flags);
        if (go_pwrite_all(wfd, word, 4, ph[cave_seg].pos + 4) != 0) return -1;
    }
    if (tr->rw_index < GO_MAX_PH) {
        unsigned char mem[8];
        go_wr64(mem, tr->rw_orig_memsz);
        if (go_pwrite_all(wfd, mem, 8, ph[tr->rw_index].pos + 40) != 0) return -1;
    }
    struct stat now;
    if ((tr->reserved & GO_OWN_SEGMENT) && fstat(wfd, &now) == 0 && (uint64_t)now.st_size == cave_off + tr->total_size &&
        tr->text_orig_filesz <= cave_off && cave_off - tr->text_orig_filesz < 64) {
        return ftruncate(wfd, (off_t)tr->text_orig_filesz); // (something added behind the code since: it stays, and zeros before it)
    }
    unsigned char *zero = (unsigned char *)calloc(1, tr->total_size);
    if (!zero) return -1;
    int rc = go_pwrite_all(wfd, zero, tr->total_size, cave_off);
    free(zero);
    return rc;
}

// CORTEX_NO_GOSYS=1 (any value but empty or 0): no code is added to Go programs, and the code that is
// in one is taken out again, so that a program can be run as it was built, to see whether a fault
// is the program's or the code's. The marker of a prepared program says it (static_marker).
static int go_disabled(void) {
    const char *v = getenv("CORTEX_NO_GOSYS");
    return v && v[0] != '\0' && strcmp(v, "0") != 0;
}

// The connection for the code at cave_v and a call at site_v; 0 when there is none (a file of 4 GB)
static int go_connect(uint64_t cave_v, uint64_t site_v, struct go_conn *c) {
    memset(c, 0, sizeof(*c));
    uint64_t thunk_v = cave_v + GOSYS_THUNKS_OFF;
    c->site[2] = go_branch(0x14000000u, (int64_t)thunk_v - (int64_t)site_v);
    c->to_entry = go_branch(0x94000000u, (int64_t)(cave_v + GOSYS_ENTRY_OFF) - (int64_t)(thunk_v + 12));
    c->back[0] = go_branch(0x14000000u, (int64_t)(site_v + 4) - (int64_t)(thunk_v + 24));
    if (c->site[2] && c->to_entry && c->back[0]) return 1;
    memset(c, 0, sizeof(*c));
    int ok = 1;
    c->far = 1;
    c->site[0] = go_adrp(16, site_v - 8, thunk_v, &ok);
    c->site[1] = 0x91000210u | ((uint32_t)(thunk_v & 0xfff) << 10); // add x16, x16, #lo12
    c->site[2] = GO_BR_X16;
    c->to_entry = go_branch(0x94000000u, (int64_t)(cave_v + GOSYS_ENTRY_OFF) - (int64_t)(thunk_v + 24));
    c->back[0] = go_adrp(16, thunk_v + 36, site_v + 4, &ok);
    c->back[1] = 0x91000210u | ((uint32_t)((site_v + 4) & 0xfff) << 10);
    c->back[2] = GO_BR_X16;
    return ok && c->to_entry ? 2 : 0;
}

// Whether the calls without an error jump to the code at cave_v already
static int go_noerrs_done(int fd, const struct go_noerrs *noerrs, uint64_t cave_v) {
    for (int i = 0; i < noerrs->n; i++) {
        uint32_t w[GO_NOERR_WORDS];
        unsigned char b[GO_NOERR_WORDS * 4];
        if (!go_noerr_jump(&noerrs->at[i], cave_v, w)) continue;
        if (pread(fd, b, sizeof(b), (off_t)noerrs->at[i].off) != (ssize_t)sizeof(b)) return 0;
        for (int k = 0; k < GO_NOERR_WORDS; k++)
            if (rd32(b + 4 * k) != w[k]) return 0;
    }
    return 1;
}

// The call sites' new instructions: the jumps of the calls without an error, then the branch of Syscall6,
// or the three of a far connection
static int go_write_site(int wfd, const struct go_conn *cn, uint64_t site_off, const struct go_noerrs *noerrs, uint64_t cave_v) {
    unsigned char w[12];
    for (int i = 0; i < noerrs->n; i++) {
        uint32_t j[GO_NOERR_WORDS];
        unsigned char b[GO_NOERR_WORDS * 4];
        if (!go_noerr_jump(&noerrs->at[i], cave_v, j)) continue;
        for (int k = 0; k < GO_NOERR_WORDS; k++) wr32(b + 4 * k, j[k]);
        if (go_pwrite_all(wfd, b, sizeof(b), (uint64_t)noerrs->at[i].off) != 0) return -1;
    }
    if (!cn->far) {
        wr32(w, cn->site[2]);
        return go_pwrite_all(wfd, w, 4, site_off);
    }
    wr32(w, cn->site[0]);
    wr32(w + 4, cn->site[1]);
    wr32(w + 8, cn->site[2]);
    return go_pwrite_all(wfd, w, 12, site_off - 8);
}

// Adds the code to the program, or brings it up to date. Returns 1 when it changed the file, 0 when
// there was nothing to do (not a Go program of a kind the code can serve, or already done), -1 when
// the file could not be changed (it is started as it is).
static int prepare_go_program(int fd, const char *path, const struct stat *st) {
    struct go_ph ph[GO_MAX_PH];
    uint16_t etype = 0, machine = 0;
    int n = go_read_phdrs(fd, ph, &etype, &machine);
    if (n < 0) return -1;
    if (machine != EM_AARCH64 || (etype != GO_ET_EXEC && etype != GO_ET_DYN)) return 0;

    int found = 0;
    struct go_noerrs noerrs;
    int64_t site_off = go_find_syscall6(fd, ph, n, &found, &noerrs);
    if (found != 1) return 0; // not a Go of 1.19 or newer (or its function is not there once)

    // The loadable segments, by address
    int order[GO_MAX_PH], nl = 0;
    for (int i = 0; i < n; i++) {
        if (ph[i].type != 1 /* PT_LOAD */) continue;
        int k = nl++;
        while (k > 0 && ph[order[k - 1]].vaddr > ph[i].vaddr) {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = i;
    }
    if (nl < 2) return 0;

    // The call site must be in a segment that is mapped as code
    uint64_t site_v = 0;
    for (int i = 0; i < nl; i++) {
        const struct go_ph *s = &ph[order[i]];
        if ((s->flags & GO_PF_X) && (uint64_t)site_off >= s->offset && (uint64_t)site_off < s->offset + s->filesz)
            site_v = s->vaddr + ((uint64_t)site_off - s->offset);
    }
    if (site_v == 0) return 0;

    struct gosys_hdr strings;
    memset(&strings, 0, sizeof(strings));
    memcpy(strings.magic, "CXGOSYS1", 8);
    strings.version = GOSYS_VERSION;
    if (go_make_header(&strings) != 0) return 0;

    unsigned char *img = (unsigned char *)malloc(GOSYS_BLOB_SIZE);
    unsigned char *have = (unsigned char *)malloc(GOSYS_BLOB_SIZE);
    if (!img || !have) {
        free(img);
        free(have);
        return -1;
    }
    int wfd = -1, made_writable = 0, changed = 0, rc = 0;
    unsigned char word[4];

    // An earlier run's code: it ends the segment it is in, and says what it changed
    int cave_seg = -1;
    struct gosys_trailer tr;
    memset(&tr, 0, sizeof(tr));
    for (int i = 0; i < nl && cave_seg < 0; i++) {
        const struct go_ph *s = &ph[order[i]];
        if (s->filesz < sizeof(tr) + sizeof(struct gosys_hdr)) continue;
        struct gosys_trailer t;
        if (pread(fd, &t, sizeof(t), (off_t)(s->offset + s->filesz - sizeof(t))) != (ssize_t)sizeof(t)) continue;
        if (memcmp(t.magic, "CXGOEND1", 8) != 0 || t.total_size > s->filesz || t.total_size < sizeof(t) + sizeof(struct gosys_hdr)) continue;
        tr = t;
        cave_seg = order[i];
    }

    if (go_disabled()) {
        if (cave_seg >= 0) {
            wfd = go_open_for_write(fd, st, path, &made_writable);
            if (wfd < 0) {
                rc = -1;
            } else {
                rc = go_undo(wfd, ph, cave_seg, &tr, site_off, &noerrs);
                changed = rc == 0;
            }
        }
        goto done;
    }

    if (cave_seg >= 0) {
        uint64_t cave_off = ph[cave_seg].offset + ph[cave_seg].filesz - tr.total_size;
        uint64_t cave_v = ph[cave_seg].vaddr + (cave_off - ph[cave_seg].offset);
        int same = 0, site_ok = 0;
        struct go_conn cn;
        memset(&cn, 0, sizeof(cn));
        // Is it what would be put there now? (the code of an older Cortex differs)
        if (tr.total_size == GOSYS_BLOB_SIZE && tr.rw_index < (uint32_t)n && ph[tr.rw_index].type == 1 &&
            go_connect(cave_v, site_v, &cn) && cn.far == (int)(tr.reserved & GO_FAR)) {
            uint64_t scratch_v = go_align_up(ph[tr.rw_index].vaddr + tr.rw_orig_memsz, 64);
            go_build_image(img, &strings, cave_v, scratch_v, &cn, &tr);
            same = pread(fd, have, GOSYS_BLOB_SIZE, (off_t)cave_off) == (ssize_t)GOSYS_BLOB_SIZE &&
                   memcmp(have, img, GOSYS_BLOB_SIZE) == 0 &&
                   ph[tr.rw_index].memsz == scratch_v - ph[tr.rw_index].vaddr + GOSYS_SCRATCH_SIZE;
        }
        unsigned char cur[12];
        if (same) {
            size_t from = cn.far ? 0 : 2; // the words of cn.site that matter
            size_t len = (3 - from) * 4;
            site_ok = pread(fd, cur, len, (off_t)site_off - (off_t)(2 - from) * 4) == (ssize_t)len;
            for (size_t k = from; site_ok && k < 3; k++) site_ok = rd32(cur + (k - from) * 4) == cn.site[k];
            site_ok = site_ok && go_noerrs_done(fd, &noerrs, cave_v);
        }
        if (same && site_ok) goto done;

        wfd = go_open_for_write(fd, st, path, &made_writable);
        if (wfd < 0) {
            rc = -1;
            goto done;
        }
        if (same) {
            // The code is there, only the branch is not (a patch that was cut short)
            rc = go_write_site(wfd, &cn, (uint64_t)site_off, &noerrs, cave_v);
            changed = rc == 0;
            goto done;
        }
        // An older code, or other strings: back to the plain program, then patch again
        if (go_undo(wfd, ph, cave_seg, &tr, site_off, &noerrs) != 0) {
            rc = -1;
            goto done;
        }
        const struct timespec times[2] = { st->st_atim, st->st_mtim };
        futimens(wfd, times);
        close(wfd);
        wfd = -1;
        if (made_writable) fchmod(fd, st->st_mode & 07777);
        free(img);
        free(have);
        struct stat plain = *st, now;
        if (fstat(fd, &now) == 0) plain.st_size = now.st_size; // shorter, without the code at its end
        return prepare_go_program(fd, path, &plain);
    }

    // A place for the code: the end of a segment that is followed by padding up to the next one. The
    // padding need not begin where the segment ends: a program linked with its section headers, its
    // .comment and .shstrtab between two segments (Antigravity: 4,5 KB of them before 14 KB of zeros,
    // #118) has the code after them, in the first zeros that hold it. The segment is made to reach
    // the end of the code, so those bytes become part of it, unchanged, and taking the code out
    // gives the segment its old size again.
    uint64_t total = GOSYS_BLOB_SIZE;
    int text = -1;
    uint64_t cave_v = 0, cave_off = 0;
    for (int pass = 0; pass < 2 && text < 0; pass++) {
        for (int k = 0; k + 1 < nl && text < 0; k++) {
            const struct go_ph *s = &ph[order[k]], *nx = &ph[order[k + 1]];
            if (pass == 0 ? !(s->flags & GO_PF_X) : (s->flags & GO_PF_W)) continue;
            if (s->memsz != s->filesz || s->filesz == 0) continue;
            // The room is what is left of the file up to the next segment (a part of it, for a
            // file with a long stretch of other things between the two)
            uint64_t pad_from = s->offset + s->filesz;
            uint64_t room_end = nx->offset < (uint64_t)st->st_size ? nx->offset : (uint64_t)st->st_size;
            if (room_end < pad_from + total) continue;
            if (room_end - pad_from > GO_MAX_PADDING) room_end = pad_from + GO_MAX_PADDING;
            uint64_t room = room_end - pad_from;
            unsigned char *pad = (unsigned char *)malloc(room);
            if (!pad) continue;
            if (pread(fd, pad, room, (off_t)pad_from) != (ssize_t)room) {
                free(pad);
                continue;
            }
            uint64_t v = go_align_up(s->vaddr + s->filesz, 64);
            for (;;) {
                uint64_t off = s->offset + (v - s->vaddr);
                if (off + total > room_end) break;
                // The next segment starts a page of its own (Go's linker), or the code ends a page (of
                // 64 KB, the largest) before the one where it starts (the system's linker, for cgo: #101)
                if ((nx->vaddr & 0x3fff) == 0 ? v + total > nx->vaddr : go_align_up(v + total, 0x10000) > (nx->vaddr & ~(uint64_t)0xffff))
                    break; // a place further on is no nearer to the next segment
                // Only zeros may be written over; if there is another byte, the next place is the
                // first one after the last of them
                uint64_t from = off - pad_from, used = 0;
                for (uint64_t i = total; i > 0; i--) {
                    if (pad[from + i - 1] != 0) {
                        used = i;
                        break;
                    }
                }
                if (used == 0) {
                    text = order[k];
                    cave_v = v;
                    cave_off = off;
                    break;
                }
                v += go_align_up(used, 64);
            }
            free(pad);
        }
    }
    int rw = order[nl - 1], own = 0;
    uint64_t scratch_v = go_align_up(ph[rw].vaddr + ph[rw].memsz, 64), own_align = 0;
    if (text < 0) {
        text = go_own_segment(fd, ph, n, st, scratch_v + GOSYS_SCRATCH_SIZE, &cave_v, &cave_off, &own_align);
        own = text >= 0;
    }
    struct go_conn cn;
    memset(&cn, 0, sizeof(cn));
    if (text < 0 || !(ph[rw].flags & GO_PF_W) || rw == text || !go_connect(cave_v, site_v, &cn)) goto done;

    struct gosys_trailer info;
    memset(&info, 0, sizeof(info));
    info.text_orig_filesz = own ? (uint64_t)st->st_size : ph[text].filesz;
    info.text_orig_flags = ph[text].flags;
    info.rw_orig_memsz = ph[rw].memsz;
    info.text_index = (uint32_t)text;
    info.rw_index = (uint32_t)rw;
    info.site_file_off = (uint64_t)site_off;
    info.reserved = (cn.far ? GO_FAR : 0u) | (own ? GO_OWN_SEGMENT : 0u);
    info.reserved2 = own_align;
    go_build_image(img, &strings, cave_v, scratch_v, &cn, &info);

    wfd = go_open_for_write(fd, st, path, &made_writable);
    if (wfd < 0) {
        rc = -1;
        goto done;
    }
    // The code first and the call site last: whatever is cut short leaves a program that runs
    unsigned char sz[16];
    unsigned char mem[8];
    go_wr64(mem, scratch_v - ph[rw].vaddr + GOSYS_SCRATCH_SIZE);
    go_wr64(sz, cave_v + GOSYS_BLOB_SIZE - ph[text].vaddr);
    go_wr64(sz + 8, cave_v + GOSYS_BLOB_SIZE - ph[text].vaddr);
    rc = go_pwrite_all(wfd, img, GOSYS_BLOB_SIZE, cave_off);
    if (rc != 0 && own && ftruncate(wfd, st->st_size) != 0) goto done; // a full disk: nothing of it stays
    if (rc == 0) rc = go_pwrite_all(wfd, mem, 8, ph[rw].pos + 40);
    if (rc == 0 && own) rc = go_write_own_header(wfd, &ph[text], 1, 0, 0, cave_off, cave_v);
    if (rc == 0 && !own) rc = go_pwrite_all(wfd, sz, 16, ph[text].pos + 32);
    if (rc == 0 && !own && !(ph[text].flags & GO_PF_X)) {
        wr32(word, ph[text].flags | GO_PF_X);
        rc = go_pwrite_all(wfd, word, 4, ph[text].pos + 4);
    }
    if (rc == 0) rc = go_write_site(wfd, &cn, (uint64_t)site_off, &noerrs, cave_v);
    changed = rc == 0;

done:
    free(img);
    free(have);
    if (wfd >= 0) {
        // Keep the times: make and friends must not see a rebuilt program.
        const struct timespec times[2] = { st->st_atim, st->st_mtim };
        futimens(wfd, times);
        close(wfd);
    }
    if (made_writable) fchmod(fd, st->st_mode & 07777);
    if (rc != 0) return -1;
    return changed ? 1 : 0;
}

#endif /* CORTEX_HAVE_GOSYS */
