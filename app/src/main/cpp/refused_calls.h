// The AArch64 system calls below 424 that no version of Android lets an app make: they are not in the
// lists its seccomp filter for apps is made from (bionic's SYSCALLS.TXT and SECCOMP_*.TXT), and one of
// them ends a program with SIGSYS. libcortex-hook.so answers that signal in dynamic programs; the code
// for static ones (cortex-exec.c) and for Go's (gosys/gosys.c) looks here before it makes the call.
// TypeScript 7's compiler, a Go program, asks for fanotify when it starts (#132).
//
// Not here: the calls that change the ids (static_ids.h answers them), accept(), which is made as
// accept4(), and the calls from 424 on, newer than Android's lists.
#ifndef CORTEX_REFUSED_CALLS_H
#define CORTEX_REFUSED_CALLS_H

#define CORTEX_NR_ACCEPT 202
#define CORTEX_NR_ACCEPT4 242
// prctl(PR_GET_SECCOMP) is 0 without a filter: root of the phone (tsu) has none, and may make the calls
#define CORTEX_NR_PRCTL 167
#define CORTEX_PR_GET_SECCOMP 21

// 0 for a call that is made; else what it answers: -EPERM where the kernel tells a program without
// privileges so, -ENOSYS for the rest, as on a kernel that was built without it
static long android_refused_call(long nr) {
    switch (nr) {
    case 39: case 40: case 51:            // umount2 mount chroot
    case 58: case 89: case 116:           // vhangup acct syslog
    case 104: case 105: case 106:         // kexec_load init_module delete_module
    case 112: case 170: case 171:         // clock_settime settimeofday adjtimex
    case 142: case 161: case 162:         // reboot sethostname setdomainname
    case 224: case 225:                   // swapon swapoff
    case 262: case 265: case 266:         // fanotify_init open_by_handle_at clock_adjtime
    case 273: case 294:                   // finit_module kexec_file_load
        return -1; // -EPERM
    case 18: case 42:                     // lookup_dcookie nfsservctl
    case 180: case 181: case 182: case 183: case 184: case 185: // mq_*
    case 186: case 187: case 188: case 189:                     // msg*
    case 190: case 191: case 192: case 193:                     // sem*
    case 194: case 195: case 196: case 197:                     // shm*
    case 217: case 218: case 219:         // add_key request_key keyctl
    case 234: case 235: case 236: case 237: case 238: case 239: // remap_file_pages mbind *_mempolicy *_pages
    case 263: case 264:                   // fanotify_mark name_to_handle_at
    case 272:                             // kcmp
    case 288: case 289: case 290:         // pkey_mprotect pkey_alloc pkey_free
    case 292: case 293:                   // io_pgetevents rseq
        return -38; // -ENOSYS
    default:
        return 0;
    }
}

#endif
