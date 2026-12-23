// What the runner (cortex-exec.c) and the hook (hook/debuggers.c, hook/setup.c) agree on so that a
// debugger finds a program of Cortex the way it finds one the kernel started (#123).
//
// The kernel only ever starts the runner, and what it says about the process (/proc/PID/auxv, the
// auxiliary vector at the top of the stack) describes the runner for good: AT_ENTRY and AT_PHDR are
// the runner's and AT_BASE, where the dynamic linker is, is 0. Debuggers find a program by exactly
// these, and look for them when execve() has returned, before the program's first instruction. Two
// things make up for it:
//
//  - The vector on the stack is corrected, by the runner and then by the hook when ld.so has loaded the
//    program, and the hook answers reads of /proc/PID/auxv from it (files.c).
//  - The hook of the debugger lets a program that has just been started run through the runner before
//    the debugger hears of it. It puts CORTEX_TRACED_REQUEST in a register that is 0 when a program
//    starts, and the runner then stops with a breakpoint, struct cortex_traced_start in x0 (r0), where
//    it would have jumped to the program.
#ifndef CORTEX_TRACED_START_H
#define CORTEX_TRACED_START_H

// An entry of the auxiliary vector a program started through ld.so gets: where the kernel's own vector
// is on the stack. Types this high are nobody's (and it is below a page's size, which programs that
// search the stack for the vector take for the end of the types).
#define AT_CORTEX_KERNEL_AUXV 0xC0E

// And where the kernel's copy of the path is that execve() was given (AT_EXECFN), the runner's. The vector
// that prctl(PR_GET_AUXV) gives (Linux 6.4 and newer) is one the kernel keeps for itself, out of reach, but
// the path in it is in the program's own memory: the program's is put there (put_execfn). Ubuntu
// 26.04's coreutils is one program under a hundred names that asks this way which of them it is.
#define AT_CORTEX_KERNEL_EXECFN 0xC0F

// Writes `path` in place of `old`, which is as long as it is: only the name when the path does not fit
static inline void put_execfn(char *old, const char *path) {
    unsigned long room = 0, len = 0, name = 0;
    while (old[room]) room++;
    while (path[len]) {
        if (path[len] == '/' && path[len + 1]) name = len + 1;
        len++;
    }
    if (len > room) {
        path += name;
        len -= name;
    }
    if (len > room) return;
    volatile char *to = old; // volatile: the runner has no memcpy() and memset() for the compiler to call
    for (unsigned long i = 0; i < room; i++) to[i] = i < len ? path[i] : '\0';
}

// The two words before the runner's first instruction
#define CORTEX_ENTRY_MARK0 0x54524358 // "XCRT"
#define CORTEX_ENTRY_MARK1 0x31304741 // "AG01"
#define CORTEX_STR2(x) #x
#define CORTEX_STR(x) CORTEX_STR2(x)

// In x9 (r9) at the runner's first instruction
#define CORTEX_TRACED_REQUEST 0x43785472

// Words of the process's size: the hook reads them with ptrace()
struct cortex_traced_start {
    unsigned long magic;       // CORTEX_TRACED_REQUEST
    unsigned long sp;          // what the program starts with
    unsigned long entry;
    unsigned long auxv;        // the vector it is given
    unsigned long kernel_auxv; // and the kernel's
    unsigned long ldso;        // where ld.so is, when it is what was started, with the program as its argument
};

#endif
