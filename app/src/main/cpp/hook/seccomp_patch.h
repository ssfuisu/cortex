// The seccomp-blocked system calls in the code of glibc, found and patched in a buffer. Shared by
// libcortex-hook.so (static programs, static_programs.c) and libcortex-run.so (the C library of a rootfs
// that Cortex did not make, cortex-run.c).
#ifndef CORTEX_SECCOMP_PATCH_H
#define CORTEX_SECCOMP_PATCH_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define CORTEX_STATIC_WINDOW 16 // instructions between "mov x8, #nr" and its "svc #0"

// What stands in for a call that changes the ids: "movz x0, #0, lsl #32", which is x0 = 0 written as no
// compiler writes it. libcortex-exec.so knows the call by it (the number is still in x8) and does what
// it asks for (static_ids.h); without it, it answers 0.
#define CORTEX_ID_CALL_INSN 0xd2c00000u

// AArch64: what the SIGSYS handler answers for syscall `nr`: 1 for 0, 2 for -ENOSYS, 0 to leave it.
// set_robust_list keeps the script's no-op (x0 then holds its non-error first argument). 4: 0, from
// the instruction above.
static int a64_blocked_syscall(unsigned int nr) {
    switch (nr) {
    case 99: // set_robust_list
        return 3;
    case 100: // get_robust_list
        return 1;
    case 143: case 144: case 145: case 146: case 147: case 149: // setregid setgid setreuid setuid setresuid setresgid
    case 151: case 152: case 159: // setfsuid setfsgid setgroups
        return 4;
    case 97: case 217: case 218: case 219: // unshare add_key request_key keyctl
    case 268: case 277: case 280: case 293: // setns seccomp bpf rseq
        return 2;
    default:
        return (nr >= 424 && nr < 512) ? 2 : 0; // newer than Android's filter (clone3, close_range, ...)
    }
}

static uint32_t rd32(const unsigned char *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static void wr32(unsigned char *p, uint32_t v) { p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff; }
static void wr16(unsigned char *p, uint16_t v) { p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; }

// An AArch64 instruction that ends the search for the "svc #0" of a "mov x8, #nr": a branch, another
// svc, or anything with x8 in its first register field (another write to x8, most likely).
static int a64_ends_syscall_window(uint32_t insn) {
    if ((insn & 0x1f) == 8) return 1;
    if ((insn & 0xffe0001f) == 0xd4000001u) return 1;  // svc #imm
    if ((insn & 0x7c000000u) == 0x14000000u) return 1; // b, bl
    if ((insn & 0xff000010u) == 0x54000000u) return 1; // b.cond
    if ((insn & 0x7e000000u) == 0x34000000u) return 1; // cbz, cbnz
    if ((insn & 0x7e000000u) == 0x36000000u) return 1; // tbz, tbnz
    if ((insn & 0xfe000000u) == 0xd6000000u) return 1; // br, blr, ret
    return 0;
}

// The calls whose "mov" is in data[start, end), their "svc" looked for up to `limit` (the end of
// what was read: the file is read a piece at a time)
static size_t a64_patch_seccomp_syscalls_lim(unsigned char *data, size_t start, size_t end, size_t limit) {
    size_t patched = 0;
    start = (start + 3) & ~(size_t)3;
    if (end > limit) end = limit;
    for (size_t pos = start; pos + 4 <= end; pos += 4) {
        uint32_t insn = rd32(data + pos);
        // movz x8, #nr / movz w8, #nr
        if ((insn & 0x7fe0001fu) != 0x52800008u) continue;
        int result = a64_blocked_syscall((insn >> 5) & 0xffff);
        if (!result) continue;
        for (size_t s = pos + 4, i = 0; s + 4 <= limit && i < CORTEX_STATIC_WINDOW; s += 4, i++) {
            uint32_t next = rd32(data + s);
            if (next == 0xd4000001u) { // svc #0
                wr32(data + s, result == 3 ? 0xd503201fu  /* nop */
                             : result == 4 ? CORTEX_ID_CALL_INSN
                             : result == 1 ? 0xd2800000u  /* mov x0, #0 */
                                           : 0x928004a0u); /* mov x0, #-38 */
                patched++;
                break;
            }
            if (a64_ends_syscall_window(next)) break;
        }
    }
    return patched;
}

// A program an older Cortex patched has "mov x0, #0" where its calls that change the ids were: these
// become the instruction above. Only where glibc's test of the result follows, so that no other
// "mov x0, #0" can be taken for one.
static size_t a64_mark_id_calls(unsigned char *data, size_t start, size_t end, size_t limit) {
    size_t marked = 0;
    start = (start + 3) & ~(size_t)3;
    if (end > limit) end = limit;
    for (size_t pos = start; pos + 4 <= end; pos += 4) {
        uint32_t insn = rd32(data + pos);
        if ((insn & 0x7fe0001fu) != 0x52800008u || a64_blocked_syscall((insn >> 5) & 0xffff) != 4) continue;
        for (size_t s = pos + 4, i = 0; s + 8 <= limit && i < CORTEX_STATIC_WINDOW; s += 4, i++) {
            uint32_t next = rd32(data + s), test = rd32(data + s + 4);
            if (next == 0xd2800000u && (test == 0xb140041fu || test == 0xb13ffc1fu)) { // cmn x0, #1, lsl #12; cmn x0, #0xfff
                wr32(data + s, CORTEX_ID_CALL_INSN);
                marked++;
                break;
            }
            if (a64_ends_syscall_window(next)) break;
        }
    }
    return marked;
}

static size_t a64_patch_seccomp_syscalls(unsigned char *data, size_t start, size_t end) {
    return a64_patch_seccomp_syscalls_lim(data, start, end, end);
}

// 32-bit ARM: the three calls glibc makes on its own, with the exact patterns of the script
// (ARM mode, Thumb-2 with r7, and Thumb-2 through __libc_do_syscall with r12).
static long thumb_bl_target(const unsigned char *data, size_t size, size_t off) {
    if (off + 4 > size) return -1;
    uint16_t hw1 = rd16(data + off), hw2 = rd16(data + off + 2);
    if ((hw1 & 0xf800) != 0xf000 || (hw2 & 0xd000) != 0xd000) return -1;
    long s = (hw1 >> 10) & 1;
    long imm10 = hw1 & 0x3ff;
    long j1 = (hw2 >> 13) & 1, j2 = (hw2 >> 11) & 1;
    long imm11 = hw2 & 0x7ff;
    long i1 = (j1 ^ s) ^ 1, i2 = (j2 ^ s) ^ 1;
    long imm25 = (s << 24) | (i1 << 23) | (i2 << 22) | (imm10 << 12) | (imm11 << 1);
    if (s) imm25 -= (1L << 25);
    return (long)off + 4 + imm25;
}

static size_t arm_patch_seccomp_syscalls(unsigned char *data, size_t start, size_t end) {
    static const struct { uint32_t movw_r7; uint32_t repl; } arm[] = {
        { 0xe3007152u, 0xe320f000u }, // movw r7, #338 (set_robust_list) -> nop
        { 0xe30071b3u, 0xe3e00025u }, // movw r7, #435 (clone3) -> mvn r0, #37
        { 0xe300718eu, 0xe3e00025u }, // movw r7, #398 (rseq) -> mvn r0, #37
    };
    static const struct { uint16_t hw1, hw2; int nop_only; } thumb_r7[] = {
        { 0xf240, 0x1752, 1 }, // movw r7, #338
        { 0xf240, 0x17b3, 0 }, // movw r7, #435
        { 0xf240, 0x178e, 0 }, // movw r7, #398
    };
    static const struct { uint16_t hw1, hw2; uint16_t repl1, repl2; } thumb_r12[] = {
        { 0xf44f, 0x7ca9, 0xf04f, 0x0000 }, // mov.w r12, #338 -> mov.w r0, #0
        { 0xf44f, 0x7cc7, 0xf06f, 0x0025 }, // mov.w r12, #398 -> mvn.w r0, #37
        { 0xf240, 0x1cb3, 0xf06f, 0x0025 }, // movw r12, #435 -> mvn.w r0, #37
    };
    static const unsigned char do_syscall_stub[6] = { 0x80, 0xb5, 0x67, 0x46, 0x00, 0xdf };
    size_t patched = 0;

    size_t a4 = (start + 3) & ~(size_t)3, e4 = end & ~(size_t)3;
    for (size_t pos = a4; pos + 4 < e4; pos += 4) {
        uint32_t insn = rd32(data + pos);
        for (size_t k = 0; k < sizeof(arm) / sizeof(arm[0]); k++) {
            if (insn != arm[k].movw_r7) continue;
            for (size_t s = pos + 4; s < e4 && s < pos + 68; s += 4) {
                if (rd32(data + s) == 0xef000000u) { // svc #0
                    wr32(data + s, arm[k].repl);
                    patched++;
                    break;
                }
            }
        }
    }

    size_t a2 = (start + 1) & ~(size_t)1, e2 = end & ~(size_t)1;
    for (size_t t = a2; t + 4 < e2; t += 2) {
        uint16_t hw1 = rd16(data + t), hw2 = rd16(data + t + 2);
        int matched_r7 = 0;
        for (size_t k = 0; k < sizeof(thumb_r7) / sizeof(thumb_r7[0]); k++) {
            if (hw1 != thumb_r7[k].hw1 || hw2 != thumb_r7[k].hw2) continue;
            matched_r7 = 1;
            size_t limit = (e2 - 2 < t + 64 ? e2 - 2 : t + 64) + 2;
            for (size_t s = t + 4; s < limit; s += 2) {
                if (rd16(data + s) == 0xdf00) { // svc #0
                    if (!thumb_r7[k].nop_only) {
                        wr16(data + t, 0xf06f); // mvn.w r0, #37 in place of the movw
                        wr16(data + t + 2, 0x0025);
                    }
                    wr16(data + s, 0xbf00); // nop
                    patched++;
                    break;
                }
            }
            break;
        }
        if (matched_r7) continue;
        for (size_t k = 0; k < sizeof(thumb_r12) / sizeof(thumb_r12[0]); k++) {
            if (hw1 != thumb_r12[k].hw1 || hw2 != thumb_r12[k].hw2) continue;
            size_t limit = (e2 - 4 < t + 48 ? e2 - 4 : t + 48) + 2;
            for (size_t s = t + 4; s < limit; s += 2) {
                long target = thumb_bl_target(data, end, s);
                if (target >= (long)start && target + 6 <= (long)end && memcmp(data + target, do_syscall_stub, 6) == 0) {
                    wr16(data + s, thumb_r12[k].repl1);
                    wr16(data + s + 2, thumb_r12[k].repl2);
                    patched++;
                    break;
                }
            }
            break;
        }
    }
    return patched;
}

#ifndef EM_ARM
#define EM_ARM 40
#endif
#ifndef EM_AARCH64
#define EM_AARCH64 183
#endif

// Patches the blocked syscalls in data[start, end), code of an ELF for `e_machine`; returns how many.
static size_t patch_seccomp_syscalls(unsigned char *data, size_t start, size_t end, uint16_t e_machine) {
    if (!data || end <= start) return 0;
    if (e_machine == EM_AARCH64) return a64_patch_seccomp_syscalls(data, start, end);
    if (e_machine == EM_ARM) return arm_patch_seccomp_syscalls(data, start, end);
    return 0;
}

#endif
