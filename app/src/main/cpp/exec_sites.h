// What the hook and libcortex-exec.so (cortex-exec.c) agree on about the places where a static
// AArch64 program starts other programs (#99).
//
// A static program (musl or glibc linked in, Rust's musl builds such as Codex, BusyBox, gcc -static)
// makes its system calls itself: the hook is never loaded into it. Its execve() therefore went to
// the kernel as it was: "/bin/sh" was Android's shell (which then failed on the rootfs's libraries,
// "libc.so has bad ELF magic"), and a program of the rootfs was refused (Android 10 and newer start
// no file of an app's storage: "Permission denied"). Every static program is started through
// libcortex-exec.so, so it is the one place that can step in: before the program runs, the hook
// finds its execve calls ("mov x8, #221" ... "svc #0", and execveat's #281) and keeps where they are
// in an extended attribute of the file, with the file's size and time; the runner checks them in
// memory and makes each call go to code of its own, which starts the program the way the hook
// would (through the rootfs's dynamic linker, bash and the hook).
//
// No dependencies beyond <stdint.h>: the runner is built freestanding.

#ifndef CORTEX_EXEC_SITES_H
#define CORTEX_EXEC_SITES_H

#include <stdint.h>

#define CORTEX_EXEC_SITES_XATTR "user.cortex.execsites"
#define CORTEX_EXEC_SITES_MAGIC 0x31584543u /* "CEX1" */
#define CORTEX_EXEC_SITES_MAX 32u
#define CORTEX_EXEC_SITES_WINDOW 16u // instructions between "mov x8, #nr" and its "svc #0"

struct cortex_exec_site {
    uint64_t mov_va;  // the "mov x8, #nr" (link-time address)
    uint64_t svc_va;  // its "svc #0"
    uint32_t nr;      // 221 execve, 281 execveat
    uint32_t pad;
};

struct cortex_exec_sites {
    uint32_t magic;
    uint32_t count;
    int64_t size;      // the file's size and modification time when the sites were found
    int64_t mtime_sec;
    int64_t mtime_nsec;
    struct cortex_exec_site site[CORTEX_EXEC_SITES_MAX];
};

#define CORTEX_EXEC_SITES_HEAD 32u // bytes before site[0]

static inline uint32_t cxs_rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Whether insn is "movz x8, #nr" or "movz w8, #nr" for one of the calls kept: its number, else 0
static inline uint32_t cxs_exec_mov(uint32_t insn) {
    if ((insn & 0x7fe0001fu) != 0x52800008u) return 0;
    uint32_t nr = (insn >> 5) & 0xffff;
    return (nr == 221 || nr == 281) ? nr : 0;
}

// Whether an instruction between the "mov x8" and the "svc" can be moved up by one place, which
// the runner does to make room for the branch to its code: it must not depend on where it is
// (adr, adrp, a literal load), must not be a branch or another system call, and must leave x8, x16
// and x17 alone (the branch uses x16). Any register field naming x16 or x17 is refused, which
// refuses a few instructions that would be fine; such a call is then left as it is.
static inline int cxs_movable(uint32_t insn) {
    if ((insn & 0x1f000000u) == 0x10000000u) return 0;           // adr, adrp
    if ((insn & 0x3b000000u) == 0x18000000u) return 0;           // ldr (literal), prfm (literal)
    if ((insn & 0xffe0001fu) == 0xd4000001u) return 0;           // svc
    if ((insn & 0x7c000000u) == 0x14000000u) return 0;           // b, bl
    if ((insn & 0xff000010u) == 0x54000000u) return 0;           // b.cond
    if ((insn & 0x7e000000u) == 0x34000000u) return 0;           // cbz, cbnz
    if ((insn & 0x7e000000u) == 0x36000000u) return 0;           // tbz, tbnz
    if ((insn & 0xfe000000u) == 0xd6000000u) return 0;           // br, blr, ret, eret
    if ((insn & 0x1f) == 8) return 0;                            // writes x8
    uint32_t f[4] = { insn & 0x1f, (insn >> 5) & 0x1f, (insn >> 10) & 0x1f, (insn >> 16) & 0x1f };
    for (int i = 0; i < 4; i++)
        if (f[i] == 16 || f[i] == 17) return 0;
    return 1;
}

// The execve/execveat calls whose "mov" is in code[start, end) (a buffer of the file read at file
// offset `base`, in an executable segment that the program sees at `va` + (offset - seg_offset);
// the "svc" is looked for up to `limit`, the end of what was read): appended to out[*n..max), each
// one whose "svc" follows its "mov" within the window with only movable instructions between.
// Returns how many it found (also those that did not fit in out).
static inline uint32_t cxs_find_exec_sites(const unsigned char *code, uint64_t start, uint64_t end, uint64_t limit,
                                           uint64_t base, uint64_t seg_offset, uint64_t va,
                                           struct cortex_exec_site *out, uint32_t *n, uint32_t max) {
    uint32_t found = 0;
    start = (start + 3) & ~(uint64_t)3;
    for (uint64_t pos = start; pos + 4 <= end && pos + 4 <= limit; pos += 4) {
        uint32_t nr = cxs_exec_mov(cxs_rd32(code + pos));
        if (!nr) continue;
        uint64_t s = pos + 4;
        for (uint32_t i = 0; s + 4 <= limit && i < CORTEX_EXEC_SITES_WINDOW; s += 4, i++) {
            uint32_t next = cxs_rd32(code + s);
            if (next == 0xd4000001u) {
                found++;
                if (*n < max) {
                    out[*n].mov_va = va + (base + pos - seg_offset);
                    out[*n].svc_va = va + (base + s - seg_offset);
                    out[*n].nr = nr;
                    out[*n].pad = 0;
                    (*n)++;
                }
                break;
            }
            if (!cxs_movable(next)) break;
        }
    }
    return found;
}

#endif
