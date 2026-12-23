// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Debuggers (#123). gdb, radare2, lldb and Frida start a program, wait until execve() has returned
// in it, and then look where the kernel put the program and its dynamic linker, to set their
// breakpoints. In Cortex the kernel has only started the runner by then (cortex-exec.c): neither the
// program nor ld.so was there, and the debuggers set nothing ("Cannot insert breakpoint 1", or a
// program that ran to its end). So the wait calls below let a program that a debugger has just started
// go through the runner first, to where ld.so has loaded the program and nothing of it, or of its
// libraries, has run, and only then tell the debugger of the stop: same status, same signal. The
// debugger finds the program with /proc/PID/auxv, which files.c answers.
//
// Nothing of this is done for those that follow a program's system calls (strace, proot), which would
// miss the ones made meanwhile, and nothing changes for a process that waits for children it does not
// trace.

#ifndef CORTEX_HOST_TEST
#if defined(__aarch64__) || defined(__arm__)

#ifndef PTRACE_EVENT_STOP
#define PTRACE_EVENT_STOP 128
#endif
#define DBG_PTRACE_CONT 7
#define DBG_PTRACE_SYSCALL 24
#define DBG_PTRACE_SETOPTIONS 0x4200
#define DBG_PTRACE_GETEVENTMSG 0x4201
#define DBG_PTRACE_GETSIGINFO 0x4202
#define DBG_PTRACE_SETSIGINFO 0x4203
#define DBG_PTRACE_GETREGSET 0x4204
#define DBG_PTRACE_SETREGSET 0x4205
#define DBG_PTRACE_SEIZE 0x4206
#define DBG_O_TRACESECCOMP 0x80
#define DBG_EVENT_EXEC 4

#if defined(__aarch64__)
struct dbg_regs { unsigned long r[31], sp, pc, pstate; };
#define DBG_REQUEST_REG 9
#define DBG_PC(regs) ((regs)->pc)
#define DBG_BREAK 0xd4200000u // brk #0
#else
struct dbg_regs { unsigned long r[18]; }; // r0 to r15, cpsr, orig_r0
#define DBG_REQUEST_REG 9
// (a 64-bit kernel leaves the bit that says Thumb in the address an execve() starts at)
#define DBG_PC(regs) ((regs)->r[15] & ~1UL)
#define DBG_BREAK 0xe7f001f0u
#define DBG_BREAK_THUMB 0xde01u
#endif

static long (*g_real_ptrace)(int, ...) = NULL;

static long dbg_ptrace(int request, pid_t pid, unsigned long addr, void *data) {
    if (!g_real_ptrace) g_real_ptrace = (long (*)(int, ...))dlsym(RTLD_NEXT, "ptrace");
    if (!g_real_ptrace) {
        errno = ENOSYS;
        return -1;
    }
    return g_real_ptrace(request, pid, (void *)addr, data);
}

// What is known of a traced process: whether it was last let go on to its next system call, and the event message of the stop its
// debugger has been told of (the kernel forgets it when the process goes on)
static struct dbg_tracee {
    pid_t pid;
    int follows_calls;
    int has_message;
    unsigned long message;
} g_tracees[1024];
static int g_traces_seccomp = 0;

static struct dbg_tracee *dbg_tracee_of(pid_t pid) {
    return pid > 0 ? &g_tracees[(unsigned)pid % (sizeof(g_tracees) / sizeof(g_tracees[0]))] : NULL;
}

long ptrace(enum __ptrace_request request, ...) {
    va_list ap;
    va_start(ap, request);
    pid_t pid = va_arg(ap, pid_t);
    void *addr = va_arg(ap, void *);
    void *data = va_arg(ap, void *);
    va_end(ap);
    const int entry_errno = errno;
    const int req = (int)request;
    long r = dbg_ptrace(req, pid, (unsigned long)addr, data);
    if (r == -1 && errno != 0) return r;
    struct dbg_tracee *t = dbg_tracee_of(pid);
    if (req == DBG_PTRACE_SETOPTIONS || req == DBG_PTRACE_SEIZE) {
        if ((unsigned long)data & DBG_O_TRACESECCOMP) g_traces_seccomp = 1;
    } else if (req == DBG_PTRACE_GETEVENTMSG) {
        if (t && t->pid == pid && t->has_message && data) *(unsigned long *)data = t->message;
    } else if (t && (req == DBG_PTRACE_CONT || req == DBG_PTRACE_SYSCALL || req == 9 /* SINGLESTEP */ || req == 17 /* DETACH */ ||
                     req == 31 /* SYSEMU */ || req == 32 /* SYSEMU_SINGLESTEP */)) {
        t->pid = pid;
        t->follows_calls = req == DBG_PTRACE_SYSCALL || req == 31 || req == 32;
        t->has_message = 0;
    }
    // PEEKTEXT and its like set errno themselves: their answer can be -1
    if (req != PTRACE_PEEKTEXT && req != PTRACE_PEEKDATA && req != PTRACE_PEEKUSER) errno = entry_errno;
    return r;
}

static int dbg_get_regs(pid_t pid, struct dbg_regs *regs) {
    struct iovec iov = {regs, sizeof(*regs)};
    return dbg_ptrace(DBG_PTRACE_GETREGSET, pid, NT_PRSTATUS, &iov) == 0 && iov.iov_len == sizeof(*regs);
}

static int dbg_set_regs(pid_t pid, struct dbg_regs *regs) {
    struct iovec iov = {regs, sizeof(*regs)};
    return dbg_ptrace(DBG_PTRACE_SETREGSET, pid, NT_PRSTATUS, &iov) == 0;
}

static int dbg_peek(pid_t pid, unsigned long addr, unsigned long *word) {
    errno = 0;
    *word = (unsigned long)dbg_ptrace(PTRACE_PEEKDATA, pid, addr, NULL);
    return errno == 0;
}

static int dbg_read(pid_t pid, unsigned long addr, void *out, size_t len) {
    unsigned long word;
    for (size_t i = 0; i < len; i += sizeof(word)) {
        if (!dbg_peek(pid, addr + i, &word)) return 0;
        memcpy((char *)out + i, &word, len - i < sizeof(word) ? len - i : sizeof(word));
    }
    return 1;
}

static int dbg_poke(pid_t pid, unsigned long addr, unsigned long word) {
    return dbg_ptrace(PTRACE_POKEDATA, pid, addr, (void *)word) == 0;
}

// The signals that arrive while the program is on its way: sent again when it is there
struct dbg_held { int count; int signals[16]; };

// Lets the process go on until it stops with a breakpoint, whose registers are then in *regs. 0 when
// something else came first (the process ended, or an event its debugger asked for): that is in *status.
static int dbg_run_to_break(pid_t pid, struct dbg_regs *regs, struct dbg_held *held, int *status) {
    for (;;) {
        if (dbg_ptrace(DBG_PTRACE_CONT, pid, 0, NULL) != 0) return 0;
        int st = 0;
        long w;
        do w = cortex_libc_syscall(SYS_wait4, pid, &st, 0x40000000 /* __WALL */, 0);
        while (w < 0 && errno == EINTR);
        if (w != pid) return 0;
        *status = st;
        if (!WIFSTOPPED(st)) return 0;
        int event = st >> 16;
        if (event == PTRACE_EVENT_STOP || (event == 0 && WSTOPSIG(st) != SIGTRAP)) {
            if (held->count < (int)(sizeof(held->signals) / sizeof(held->signals[0]))) held->signals[held->count++] = WSTOPSIG(st);
            continue;
        }
        return event == 0 && dbg_get_regs(pid, regs);
    }
}

// Lets the process go on to an instruction (bit 0 of the address says Thumb, on 32-bit ARM)
static int dbg_run_to(pid_t pid, unsigned long addr, struct dbg_held *held, int *status) {
    unsigned long code = addr & ~1UL, at = code & ~(sizeof(long) - 1), was;
    if (!dbg_peek(pid, at, &was)) return 0;
    unsigned long with = was;
    char *place = (char *)&with + (code - at);
#if defined(__arm__)
    if (addr & 1) {
        uint16_t insn = DBG_BREAK_THUMB;
        memcpy(place, &insn, sizeof(insn));
    } else
#endif
    {
        uint32_t insn = DBG_BREAK;
        memcpy(place, &insn, sizeof(insn));
    }
    if (!dbg_poke(pid, at, with)) return 0;
    struct dbg_regs regs;
    int there = dbg_run_to_break(pid, &regs, held, status);
    if (WIFSTOPPED(*status)) dbg_poke(pid, at, was);
    return there && DBG_PC(&regs) == code;
}

// Returns from the function the process is at the first instruction of (ld.so's notification does nothing)
static int dbg_return(pid_t pid) {
    struct dbg_regs regs;
    if (!dbg_get_regs(pid, &regs)) return 0;
#if defined(__aarch64__)
    regs.pc = regs.r[30];
#else
    regs.r[15] = regs.r[14] & ~1UL;
    regs.r[16] = (regs.r[16] & ~0x20UL) | ((regs.r[14] & 1) ? 0x20 : 0);
#endif
    return dbg_set_regs(pid, &regs);
}

struct dbg_module { uintptr_t addr; int found; };

static int dbg_search_module(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    static const char what[] = "frida-agent";
    struct dbg_module *m = data;
    int here = 0;
    for (int i = 0; i < info->dlpi_phnum && !here; i++) {
        uintptr_t start = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
        here = info->dlpi_phdr[i].p_type == PT_LOAD && m->addr >= start && m->addr - start < info->dlpi_phdr[i].p_memsz;
    }
    if (!here) return 0;
    for (int i = 0; i < info->dlpi_phnum && !m->found; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || (ph->p_flags & (PF_R | PF_W)) != PF_R) continue;
        m->found = memmem((const void *)(info->dlpi_addr + ph->p_vaddr), ph->p_filesz, what, sizeof(what) - 1) != NULL;
    }
    return 1;
}

// Whether the debugger is Frida, by the library or program the wait call came from. It puts its agent
// into a program that has a C library and that it finds itself, with system calls of its own: the
// program is let go on until its libraries are ready, which is also where Frida takes one that the
// kernel started.
static int dbg_is_frida(const void *caller) {
    static uintptr_t known_page = 0;
    static int known = 0;
    uintptr_t page = (uintptr_t)caller >> 12;
    if (known_page != page) {
        struct dbg_module m = {(uintptr_t)caller, 0};
        dl_iterate_phdr(dbg_search_module, &m);
        known = m.found;
        known_page = page;
    }
    return known;
}

// What ld.so has corrected in the vector it was given (its place changes: ld.so takes its own arguments
// out of the ones before it), into the kernel's vector too. The entry of the program in *entry.
static int dbg_copy_auxv(pid_t pid, const struct cortex_traced_start *start, unsigned long *entry) {
    ElfW(auxv_t) own[CORTEX_AUXV_MAX], kernel[CORTEX_AUXV_MAX];
    int mem = open_proc_mem(pid);
    if (mem < 0) return 0;
    unsigned long long at = find_auxv_after(mem, start->sp);
    ssize_t own_len = at ? (ssize_t)syscall(SYS_pread64, mem, own, sizeof(own), CORTEX_PREAD_OFFSET(at)) : -1;
    ssize_t kernel_len = (ssize_t)syscall(SYS_pread64, mem, kernel, sizeof(kernel), CORTEX_PREAD_OFFSET(start->kernel_auxv));
    cortex_libc_syscall(SYS_close, mem);
    *entry = 0;
    for (int i = 0; i < own_len / (ssize_t)sizeof(own[0]) && own[i].a_type != AT_NULL; i++) {
        const unsigned long type = own[i].a_type, value = own[i].a_un.a_val;
        if (type == AT_ENTRY) *entry = value;
        if (type != AT_PHDR && type != AT_PHENT && type != AT_PHNUM && type != AT_ENTRY) continue;
        for (int k = 0; k < kernel_len / (ssize_t)sizeof(kernel[0]) && kernel[k].a_type != AT_NULL; k++) {
            if (kernel[k].a_type == type && kernel[k].a_un.a_val != value) {
                dbg_poke(pid, start->kernel_auxv + k * sizeof(kernel[0]) + offsetof(ElfW(auxv_t), a_un), value);
            }
        }
    }
    return *entry != 0;
}

// The function ld.so calls when it has changed what is loaded, for debuggers (r_brk), in the ld.so that
// is loaded at `ldso` in the process: the same file as this process's own. 0 when it is another one.
static unsigned long dbg_ldso_notify(pid_t pid, unsigned long ldso) {
    extern struct r_debug _r_debug __attribute__((weak));
    struct r_debug *own = &_r_debug;
    __asm__("" : "+r"(own));
    if (!own || !own->r_brk || own->r_brk <= own->r_ldbase) return 0;
    unsigned long at = ldso + (own->r_brk - own->r_ldbase), here = own->r_brk & ~1UL;
    unsigned char there[8];
    if (!dbg_read(pid, at & ~1UL, there, sizeof(there)) || memcmp(there, (const void *)here, sizeof(there)) != 0) return 0;
    return at;
}

// A stop that was reported to a debugger: when it is the end of an execve() and the program is the
// runner, the process is taken to where the kernel would have put it (see above) before the debugger
// hears of it. *status is changed when the process did not get there.
static void debugger_exec_stop(pid_t pid, int *status, const void *caller) {
    const int event = *status >> 16;
    if ((event != 0 && event != DBG_EVENT_EXEC) || g_traces_seccomp) return;
    struct dbg_tracee *t = dbg_tracee_of(pid);
    // (the stop after the system call itself is still to come, for one that follows them)
    if (event != 0 && t && t->pid == pid && t->follows_calls) return;
    const int saved_errno = errno;
    struct dbg_regs regs;
    uint32_t mark[2];
    // at the runner's first instruction? (the program's is not marked so, and a breakpoint of the
    // debugger's is elsewhere: two calls for a stop that is not this one)
    if (!dbg_get_regs(pid, &regs) || DBG_PC(&regs) < 4096 ||
        !dbg_read(pid, DBG_PC(&regs) - sizeof(mark), mark, sizeof(mark)) ||
        mark[0] != CORTEX_ENTRY_MARK0 || mark[1] != CORTEX_ENTRY_MARK1) {
        errno = saved_errno;
        return;
    }
    siginfo_t info;
    unsigned long message = 0;
    const int has_info = dbg_ptrace(DBG_PTRACE_GETSIGINFO, pid, 0, &info) == 0;
    const int has_message = event != 0 && dbg_ptrace(DBG_PTRACE_GETEVENTMSG, pid, 0, &message) == 0;

    struct dbg_held held = {0};
    struct cortex_traced_start start;
    int st = *status, there = 0;
    regs.r[DBG_REQUEST_REG] = CORTEX_TRACED_REQUEST;
    if (dbg_set_regs(pid, &regs) && dbg_run_to_break(pid, &regs, &held, &st) &&
        dbg_read(pid, regs.r[0], &start, sizeof(start)) && start.magic == CORTEX_TRACED_REQUEST) {
        // The jump the runner would have made
        memset(regs.r, 0, sizeof(regs.r));
#if defined(__aarch64__)
        regs.sp = start.sp;
        regs.pc = start.entry;
#else
        struct dbg_regs now;
        dbg_get_regs(pid, &now);
        regs.r[13] = start.sp;
        regs.r[15] = start.entry & ~1UL;
        // the state for Thumb or not, and no IT block
        regs.r[16] = (now.r[16] & ~0x0600fc20UL) | ((start.entry & 1) ? 0x20 : 0);
#endif
        there = dbg_set_regs(pid, &regs);
        unsigned long notify = there && start.ldso ? dbg_ldso_notify(pid, start.ldso) : 0;
        if (notify) {
            // ld.so calls it once before it loads the program, and again before it loads the libraries:
            // the vector then has the program's entry
            unsigned long entry = 0;
            for (int call = 0; there && call < 16; call++) {
                if (call > 0 && !dbg_return(pid)) break;
                there = dbg_run_to(pid, notify, &held, &st);
                if (there && dbg_copy_auxv(pid, &start, &entry) && entry != start.entry) break;
            }
            if (there && entry != 0 && entry != start.entry && dbg_is_frida(caller)) there = dbg_run_to(pid, entry, &held, &st);
        }
    }
    if (there) {
        if (has_info) dbg_ptrace(DBG_PTRACE_SETSIGINFO, pid, 0, &info);
        if (has_message && t) {
            t->pid = pid;
            t->message = message;
            t->has_message = 1;
        }
    } else {
        *status = st;
    }
    if (WIFSTOPPED(st)) {
        for (int i = 0; i < held.count; i++) cortex_libc_syscall(SYS_tgkill, pid, pid, held.signals[i]);
    }
    errno = saved_errno;
}

static inline void debugger_stop(pid_t pid, int *status, const void *caller) {
    if (pid > 0 && status && WIFSTOPPED(*status) && WSTOPSIG(*status) == SIGTRAP) debugger_exec_stop(pid, status, caller);
}

pid_t waitpid(pid_t pid, int *status, int options) {
    static pid_t (*orig_waitpid)(pid_t, int *, int) = NULL;
    if (!orig_waitpid) orig_waitpid = (pid_t (*)(pid_t, int *, int))dlsym(RTLD_NEXT, "waitpid");
    pid_t r = orig_waitpid(pid, status, options);
    debugger_stop(r, status, __builtin_return_address(0));
    return r;
}

pid_t wait(int *status) {
    static pid_t (*orig_wait)(int *) = NULL;
    if (!orig_wait) orig_wait = (pid_t (*)(int *))dlsym(RTLD_NEXT, "wait");
    pid_t r = orig_wait(status);
    debugger_stop(r, status, __builtin_return_address(0));
    return r;
}

pid_t wait3(int *status, int options, struct rusage *usage) {
    static pid_t (*orig_wait3)(int *, int, struct rusage *) = NULL;
    if (!orig_wait3) orig_wait3 = (pid_t (*)(int *, int, struct rusage *))cortex_next((void *)wait3, "wait3");
    pid_t r = orig_wait3(status, options, usage);
    debugger_stop(r, status, __builtin_return_address(0));
    return r;
}

pid_t wait4(pid_t pid, int *status, int options, struct rusage *usage) {
    static pid_t (*orig_wait4)(pid_t, int *, int, struct rusage *) = NULL;
    if (!orig_wait4) orig_wait4 = (pid_t (*)(pid_t, int *, int, struct rusage *))cortex_next((void *)wait4, "wait4");
    pid_t r = orig_wait4(pid, status, options, usage);
    debugger_stop(r, status, __builtin_return_address(0));
    return r;
}

int waitid(idtype_t type, id_t id, siginfo_t *info, int options) {
    static int (*orig_waitid)(idtype_t, id_t, siginfo_t *, int) = NULL;
    if (!orig_waitid) orig_waitid = (int (*)(idtype_t, id_t, siginfo_t *, int))dlsym(RTLD_NEXT, "waitid");
    int r = orig_waitid(type, id, info, options);
    // (with WNOWAIT the stop is still to be waited for)
    if (r == 0 && info && !(options & WNOWAIT) && info->si_signo == SIGCHLD && info->si_code == CLD_TRAPPED && info->si_pid > 0) {
        const int was = (info->si_status << 8) | 0x7f;
        int status = was;
        debugger_stop(info->si_pid, &status, __builtin_return_address(0));
        if (status != was) {
            info->si_code = WIFEXITED(status) ? CLD_EXITED : WIFSIGNALED(status) ? (WCOREDUMP(status) ? CLD_DUMPED : CLD_KILLED) : CLD_TRAPPED;
            info->si_status = WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? WTERMSIG(status) : status >> 8;
        }
    }
    return r;
}

#endif
#endif /* !CORTEX_HOST_TEST */
