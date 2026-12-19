// A stand-in for a Go program too big for a branch to reach the code the hook adds to it (#112:
// Antigravity's 330 MB): internal/runtime/syscall.Syscall6 as Go makes it, called with its arguments
// on the stack, at the start of 150 MB of code. It has no Go build ID note, only the build
// information in its data segment. It opens /etc/os-release, reads it, and writes it to its
// standard output, all through Syscall6.
    .section .text.start, "ax"
    .globl _start
_start:
    sub  sp, sp, #112
    mov  x28, #0x1000          // the goroutine, as Go keeps it in x28 (the added code only compares it)
    // fd = openat(AT_FDCWD, "/etc/os-release", O_RDONLY)
    mov  x0, #56
    str  x0, [sp, #8]
    mov  x0, #-100
    str  x0, [sp, #16]
    adrp x0, path
    add  x0, x0, :lo12:path
    str  x0, [sp, #24]
    str  xzr, [sp, #32]
    str  xzr, [sp, #40]
    str  xzr, [sp, #48]
    str  xzr, [sp, #56]
    bl   Syscall6
    ldr  x0, [sp, #64]
    str  x0, [sp, #88]         // kept on the stack: a Go function leaves no register
    // n = read(fd, buf, 200)
    mov  x0, #63
    str  x0, [sp, #8]
    ldr  x0, [sp, #88]
    str  x0, [sp, #16]
    adrp x0, buf
    add  x0, x0, :lo12:buf
    str  x0, [sp, #24]
    mov  x0, #200
    str  x0, [sp, #32]
    str  xzr, [sp, #40]
    str  xzr, [sp, #48]
    str  xzr, [sp, #56]
    bl   Syscall6
    ldr  x0, [sp, #64]
    str  x0, [sp, #96]
    cmp  x0, #0
    b.le 1f
    // write(1, buf, n)
    mov  x0, #64
    str  x0, [sp, #8]
    mov  x0, #1
    str  x0, [sp, #16]
    adrp x0, buf
    add  x0, x0, :lo12:buf
    str  x0, [sp, #24]
    ldr  x0, [sp, #96]
    str  x0, [sp, #32]
    str  xzr, [sp, #40]
    str  xzr, [sp, #48]
    str  xzr, [sp, #56]
    bl   Syscall6
1:  // exit_group(0)
    mov  x0, #94
    str  x0, [sp, #8]
    str  xzr, [sp, #16]
    bl   Syscall6
    b    1b

    .section .text.sys, "ax"
    .globl Syscall6
Syscall6:
    ldr  x8, [sp, #8]
    ldr  x0, [sp, #16]
    ldr  x1, [sp, #24]
    ldr  x2, [sp, #32]
    ldr  x3, [sp, #40]
    ldr  x4, [sp, #48]
    ldr  x5, [sp, #56]
    svc  #0
    cmn  x0, #4095
    b.cc 2f
    mov  x1, #-1
    str  x1, [sp, #64]
    str  xzr, [sp, #72]
    neg  x0, x0
    str  x0, [sp, #80]
    ret
2:  str  x0, [sp, #64]
    str  x1, [sp, #72]
    str  xzr, [sp, #80]
    ret

    .section .text.pad, "ax"
    .skip 0x9600000

    .data
    .balign 16
    .ascii "\xff Go buildinf:"
    .byte 8, 2
    .balign 16
path:
    .asciz "/etc/os-release"
buf:
    .skip 256
