// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// The system calls that Android's seccomp filter answers with SIGSYS, and which of them the
// SIGSYS handler (signals.c) turns into a fake success.

// The C library's syscall(). This library exports a syscall() of its own, which takes system calls on
// paths through the functions here (the rootfs is taken off what readlinkat() returns, faccessat()
// answers as root would): code of the hook that wants the kernel's answer calls this one. Looked up
// once, when the library starts, so that a child of fork() does not have to.
#ifndef CORTEX_HOST_TEST
static long (*g_libc_syscall)(long, ...) = NULL;
static long cortex_libc_syscall6(long number, long a1, long a2, long a3, long a4, long a5, long a6) {
    long (*f)(long, ...) = __atomic_load_n(&g_libc_syscall, __ATOMIC_ACQUIRE);
    if (!f) {
        f = (long (*)(long, ...))dlsym(RTLD_NEXT, "syscall");
        if (f) __atomic_store_n(&g_libc_syscall, f, __ATOMIC_RELEASE);
    }
    if (!f) {
        errno = ENOSYS;
        return -1;
    }
    return f(number, a1, a2, a3, a4, a5, a6);
}
#define cortex_libc_syscall(nr, ...) cortex_libc_syscall_n(nr, __VA_ARGS__, 0L, 0L, 0L, 0L, 0L, 0L)
#define cortex_libc_syscall_n(nr, a1, a2, a3, a4, a5, a6, ...) \
    cortex_libc_syscall6((long)(nr), (long)(a1), (long)(a2), (long)(a3), (long)(a4), (long)(a5), (long)(a6))
#else
#define cortex_libc_syscall(nr, ...) syscall(nr, __VA_ARGS__)
#endif

// The functions this library exports leave errno alone when they succeed, as the C library's do:
// programs look at errno after a call that worked (musl's and Rust's test suites, readdir() loops,
// strtol() callers), and what the hook does in between (a link that Android refuses and that is made
// another way, a look into a table that is not there) must not show (#125). expr is evaluated once;
// _PTR is for functions that answer with a pointer.
#define CORTEX_KEEP_ERRNO(expr) __extension__({ \
    const int entry_errno_ = errno;             \
    __typeof__(expr) ret_ = (expr);             \
    if (ret_ != -1) errno = entry_errno_;       \
    ret_;                                       \
})
#define CORTEX_KEEP_ERRNO_PTR(expr) __extension__({ \
    const int entry_errno_ = errno;                 \
    __typeof__(expr) ret_ = (expr);                 \
    if (ret_) errno = entry_errno_;                 \
    ret_;                                           \
})

static int is_sigsys_synthetic_success_syscall(int sys_nr) {
#if defined(__NR_setuid)
    if (sys_nr == __NR_setuid) return 1;
#endif
#if defined(__NR_setuid32)
    if (sys_nr == __NR_setuid32) return 1;
#endif
#if defined(__NR_setgid)
    if (sys_nr == __NR_setgid) return 1;
#endif
#if defined(__NR_setgid32)
    if (sys_nr == __NR_setgid32) return 1;
#endif
#if defined(__NR_setreuid)
    if (sys_nr == __NR_setreuid) return 1;
#endif
#if defined(__NR_setreuid32)
    if (sys_nr == __NR_setreuid32) return 1;
#endif
#if defined(__NR_setregid)
    if (sys_nr == __NR_setregid) return 1;
#endif
#if defined(__NR_setregid32)
    if (sys_nr == __NR_setregid32) return 1;
#endif
#if defined(__NR_setresuid)
    if (sys_nr == __NR_setresuid) return 1;
#endif
#if defined(__NR_setresuid32)
    if (sys_nr == __NR_setresuid32) return 1;
#endif
#if defined(__NR_setresgid)
    if (sys_nr == __NR_setresgid) return 1;
#endif
#if defined(__NR_setresgid32)
    if (sys_nr == __NR_setresgid32) return 1;
#endif
#if defined(__NR_setfsuid)
    if (sys_nr == __NR_setfsuid) return 1;
#endif
#if defined(__NR_setfsuid32)
    if (sys_nr == __NR_setfsuid32) return 1;
#endif
#if defined(__NR_setfsgid)
    if (sys_nr == __NR_setfsgid) return 1;
#endif
#if defined(__NR_setfsgid32)
    if (sys_nr == __NR_setfsgid32) return 1;
#endif
#if defined(__NR_setgroups)
    if (sys_nr == __NR_setgroups) return 1;
#endif
#if defined(__NR_setgroups32)
    if (sys_nr == __NR_setgroups32) return 1;
#endif
#if defined(__NR_set_robust_list)
    if (sys_nr == __NR_set_robust_list) return 1;
#endif
#if defined(__NR_get_robust_list)
    if (sys_nr == __NR_get_robust_list) return 1;
#endif
    return 0;
}

// 32-bit ARM: system calls Ubuntu's glibc makes that Android's filter refuses an app, because bionic
// makes their newer forms instead (Android's list is the calls bionic makes, plus a few). The SIGSYS
// handler answered them with ENOSYS: on an armeabi-v7a phone chmod(), rmdir(), link(), symlink(),
// chown() and lchown() failed ("chmod 0700 of directory /var/lib/apt/lists/partial failed ... (38:
// Function not implemented)" from apt), and so did send(), recv(), getpgrp() and ftruncate(): the
// desktop's picture loader (glycin) gives a shared memory file its size with it and died, and every
// program that waited for its first icon waited for ever (a black desktop). Each is made again as the
// call bionic makes for it, with the same arguments. The numbers are ARM EABI's (nr), the call
// made is the one of the library's own architecture, so the mapping is tested on any. LONG_MIN for a
// call that is not one of them; else what the call answered, a negative errno for a failure.
__attribute__((unused)) static long sigsys_arm32_legacy(int nr, long a0, long a1, long a2, long a3) {
    long r;
    switch (nr) {
    case 9: // link(old, new)
        r = cortex_libc_syscall(SYS_linkat, AT_FDCWD, a0, AT_FDCWD, a1, 0);
        break;
    case 14: // mknod(path, mode, dev)
        r = cortex_libc_syscall(SYS_mknodat, AT_FDCWD, a0, a1, a2);
        break;
    case 15: // chmod(path, mode)
        r = cortex_libc_syscall(SYS_fchmodat, AT_FDCWD, a0, a1);
        break;
    case 16:  // lchown(path, uid16, gid16)
    case 182: // chown(path, uid16, gid16)
        // the 16-bit ids: 0xffff is "leave it" (-1)
        a1 = (a1 & 0xffff) == 0xffff ? -1L : (a1 & 0xffff);
        a2 = (a2 & 0xffff) == 0xffff ? -1L : (a2 & 0xffff);
        r = cortex_libc_syscall(SYS_fchownat, AT_FDCWD, a0, a1, a2, nr == 16 ? AT_SYMLINK_NOFOLLOW : 0);
        break;
    case 93: // ftruncate(fd, length): bionic makes ftruncate64, whose length is a pair of registers
#if defined(SYS_ftruncate64) && defined(__arm__)
        r = cortex_libc_syscall(SYS_ftruncate64, a0, 0, a1, a1 < 0 ? -1L : 0L);
#else
        r = cortex_libc_syscall(SYS_ftruncate, a0, a1);
#endif
        break;
    case 198: // lchown32(path, uid, gid)
    case 212: // chown32(path, uid, gid)
        r = cortex_libc_syscall(SYS_fchownat, AT_FDCWD, a0, a1, a2, nr == 198 ? AT_SYMLINK_NOFOLLOW : 0);
        break;
    case 40: // rmdir(path)
        r = cortex_libc_syscall(SYS_unlinkat, AT_FDCWD, a0, AT_REMOVEDIR);
        break;
    case 65: // getpgrp()
        r = cortex_libc_syscall(SYS_getpgid, 0);
        break;
    case 83: // symlink(target, linkpath)
        r = cortex_libc_syscall(SYS_symlinkat, a0, AT_FDCWD, a1);
        break;
    case 285: // accept(fd, addr, len)
        r = cortex_libc_syscall(SYS_accept4, a0, a1, a2, 0);
        break;
    case 289: // send(fd, buf, len, flags)
        r = cortex_libc_syscall(SYS_sendto, a0, a1, a2, a3, 0, 0);
        break;
    case 291: // recv(fd, buf, len, flags)
        r = cortex_libc_syscall(SYS_recvfrom, a0, a1, a2, a3, 0, 0);
        break;
    default:
        return LONG_MIN;
    }
    return r < 0 ? -(long)errno : r;
}

static int is_handled_sigsys_syscall(int sys_nr) {
    if (is_sigsys_synthetic_success_syscall(sys_nr)) {
        return 1;
    }

    // Unified Linux 5.1+ syscall numbers across architectures
    if (sys_nr >= 424 && sys_nr < 512) {
        return 1;
    }

    // Architecture-specific syscall numbers guarded per target ABI
#if defined(__aarch64__)
    if (sys_nr == 97  /* __NR_unshare */ ||
        sys_nr == 217 /* __NR_add_key */ ||
        sys_nr == 218 /* __NR_request_key */ ||
        sys_nr == 219 /* __NR_keyctl */ ||
        sys_nr == 268 /* __NR_setns */ ||
        sys_nr == 277 /* __NR_seccomp */ ||
        sys_nr == 280 /* __NR_bpf */ ||
        sys_nr == 293 /* __NR_rseq */) {
        return 1;
    }
#elif defined(__arm__)
    if (sys_nr == 309 /* __NR_add_key */ ||
        sys_nr == 310 /* __NR_request_key */ ||
        sys_nr == 311 /* __NR_keyctl */ ||
        sys_nr == 337 /* __NR_unshare */ ||
        sys_nr == 375 /* __NR_setns */ ||
        sys_nr == 383 /* __NR_seccomp */ ||
        sys_nr == 386 /* __NR_bpf */ ||
        sys_nr == 398 /* __NR_rseq */) {
        return 1;
    }
#elif defined(__x86_64__)
    if (sys_nr == 248 /* __NR_add_key */ ||
        sys_nr == 249 /* __NR_request_key */ ||
        sys_nr == 250 /* __NR_keyctl */ ||
        sys_nr == 272 /* __NR_unshare */ ||
        sys_nr == 308 /* __NR_setns */ ||
        sys_nr == 317 /* __NR_seccomp */ ||
        sys_nr == 321 /* __NR_bpf */ ||
        sys_nr == 334 /* __NR_rseq */) {
        return 1;
    }
#elif defined(__i386__)
    if (sys_nr == 286 /* __NR_add_key */ ||
        sys_nr == 287 /* __NR_request_key */ ||
        sys_nr == 288 /* __NR_keyctl */ ||
        sys_nr == 310 /* __NR_unshare */ ||
        sys_nr == 346 /* __NR_setns */ ||
        sys_nr == 354 /* __NR_seccomp */ ||
        sys_nr == 357 /* __NR_bpf */ ||
        sys_nr == 386 /* __NR_rseq */) {
        return 1;
    }
#endif
    return 0;
}
