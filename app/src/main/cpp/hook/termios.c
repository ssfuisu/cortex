// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Terminal attributes where Android's SELinux policy refuses the termios2 ioctls.
//
// glibc 2.42 and newer (Ubuntu 26.04 has 2.43) read and set a terminal's attributes only with
// TCGETS2 / TCSETS2 (and isatty() is a TCGETS2), but the ioctl allowlist of the SELinux domain of
// apps only has the old TCGETS / TCSETS* for a pty: the new ones fail with EACCES. So isatty() said
// "not a terminal", and nano ("Standard input is not a terminal"), stty, tty, mc and Python's
// termios failed (#85). When the termios2 call is refused, these do what glibc 2.43 does with the
// old ioctls, which carry the same fields but the speeds only as the CBAUD bits of c_cflag.

// The kernel's values (asm-generic, also ARM): the C library's headers that build the hook may be
// older than the glibc that runs it.
#define CX_TCGETS 0x5401
#define CX_TCSETS 0x5402
#define CX_TCGETS2 0x802c542aUL
#define CX_TCSETS2 0x402c542bUL
#define CX_CBAUD 0x0000100fu
#define CX_BOTHER 0x00001000u
#define CX_CIBAUD 0x100f0000u
#define CX_IBSHIFT 16
#define CX_K_NCCS 19

struct cx_ktermios2 {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    unsigned char c_line;
    unsigned char c_cc[CX_K_NCCS];
    uint32_t c_ispeed, c_ospeed;
};

// The baud rate of a CBAUD code; `other` for BOTHER (and anything unknown), as glibc's ___cbaud_to_speed.
static uint32_t cx_cbaud_to_speed(uint32_t cbaud, uint32_t other) {
    static const uint32_t low[16] = { 0, 50, 75, 110, 134, 150, 200, 300, 600, 1200, 1800, 2400, 4800,
                                      9600, 19200, 38400 };
    static const uint32_t high[16] = { 0, 57600, 115200, 230400, 460800, 500000, 576000, 921600, 1000000,
                                       1152000, 1500000, 2000000, 2500000, 3000000, 3500000, 4000000 };
    if ((cbaud & ~CX_CBAUD) != 0) return other;
    if ((cbaud & CX_BOTHER) == 0) return low[cbaud & 0xf];
    if ((cbaud & 0xf) == 0) return other; // BOTHER
    return high[cbaud & 0xf];
}

// The CBAUD code of a baud rate, BOTHER for one that has none (glibc's ___speed_to_cbaud).
static uint32_t cx_speed_to_cbaud(uint32_t speed) {
    for (uint32_t c = 0; c < 16; c++) {
        if (cx_cbaud_to_speed(c, 0xffffffffu) == speed) return c;
        if (c > 0 && cx_cbaud_to_speed(CX_BOTHER | c, 0xffffffffu) == speed) return CX_BOTHER | c;
    }
    return CX_BOTHER;
}

// glibc's ___termios2_canonicalize_speeds
static void cx_canonicalize_speeds(struct cx_ktermios2 *k) {
    k->c_ospeed = cx_cbaud_to_speed(k->c_cflag & CX_CBAUD, k->c_ospeed);
    k->c_ispeed = cx_cbaud_to_speed((k->c_cflag >> CX_IBSHIFT) & CX_CBAUD, k->c_ispeed);
    if (!k->c_ispeed) k->c_ispeed = k->c_ospeed;
    k->c_cflag &= ~(CX_CBAUD | CX_CIBAUD);
    k->c_cflag |= cx_speed_to_cbaud(k->c_ospeed);
    k->c_cflag |= cx_speed_to_cbaud(k->c_ispeed) << CX_IBSHIFT;
}

// The kernel's attributes in glibc's struct termios, as glibc 2.43's tcgetattr() fills it.
static void cx_ktermios_to_termios(const struct cx_ktermios2 *k, struct termios *t) {
    memset(t, 0, sizeof(*t));
    t->c_iflag = k->c_iflag;
    t->c_oflag = k->c_oflag;
    t->c_cflag = k->c_cflag;
    t->c_lflag = k->c_lflag;
    t->c_line = k->c_line;
    size_t n = sizeof(t->c_cc) < CX_K_NCCS ? sizeof(t->c_cc) : CX_K_NCCS;
    memcpy(t->c_cc, k->c_cc, n);
    if (sizeof(t->c_cc) > n) memset(t->c_cc + n, _POSIX_VDISABLE, sizeof(t->c_cc) - n);
    t->c_ispeed = k->c_ispeed;
    t->c_ospeed = k->c_ospeed;
}

// What glibc 2.43's tcsetattr() hands to the kernel.
static void cx_termios_to_ktermios(const struct termios *t, struct cx_ktermios2 *k) {
    memset(k, 0, sizeof(*k));
    k->c_iflag = t->c_iflag;
    k->c_oflag = t->c_oflag;
    k->c_cflag = t->c_cflag;
    k->c_lflag = t->c_lflag;
    k->c_line = t->c_line;
    k->c_ospeed = t->c_ospeed;
    k->c_ispeed = t->c_ispeed;
    cx_canonicalize_speeds(k);
    memcpy(k->c_cc, t->c_cc, sizeof(t->c_cc) < CX_K_NCCS ? sizeof(t->c_cc) : CX_K_NCCS);
    if (k->c_ospeed == k->c_ispeed) k->c_cflag &= ~CX_CIBAUD;
}

#ifndef CORTEX_HOST_TEST

// The attributes with the old TCGETS, for a terminal whose TCGETS2 is refused. 0, or -1 with errno.
static int cx_tcgets_old(int fd, struct cx_ktermios2 *k) {
    memset(k, 0, sizeof(*k));
    if (syscall(SYS_ioctl, fd, CX_TCGETS, k) != 0) return -1;
    // A speed without a CBAUD code (BOTHER) is not in what TCGETS gives: refused, rather than read
    // as 0 baud and set back so by a read-modify-write
    if ((k->c_cflag & CX_CBAUD) == CX_BOTHER || ((k->c_cflag >> CX_IBSHIFT) & CX_CBAUD) == CX_BOTHER) {
        errno = EACCES;
        return -1;
    }
    cx_canonicalize_speeds(k);
    return 0;
}

int tcgetattr(int fd, struct termios *t) {
    static int (*orig)(int, struct termios *) = NULL;
    if (!orig) orig = (int (*)(int, struct termios *))cortex_next((void *)tcgetattr, "tcgetattr");
    int saved = errno;
    int ret = orig ? orig(fd, t) : -1;
    if (ret == 0 || (orig && errno != EACCES) || !t) return ret;
    struct cx_ktermios2 k;
    if (cx_tcgets_old(fd, &k) != 0) {
        errno = EACCES;
        return -1;
    }
    cx_ktermios_to_termios(&k, t);
    errno = saved;
    return 0;
}

int tcsetattr(int fd, int optional_actions, const struct termios *t) {
    static int (*orig)(int, int, const struct termios *) = NULL;
    if (!orig) orig = (int (*)(int, int, const struct termios *))cortex_next((void *)tcsetattr, "tcsetattr");
    int saved = errno;
    int ret = orig ? orig(fd, optional_actions, t) : -1;
    if (ret == 0 || (orig && errno != EACCES) || !t) return ret;
    unsigned long cmd = (unsigned long)((long)optional_actions - TCSANOW);
    if (cmd > 2) {
        errno = EINVAL;
        return -1;
    }
    struct cx_ktermios2 k;
    cx_termios_to_ktermios(t, &k);
    // The old ioctls only carry speeds that have a CBAUD code, and one speed for both directions
    // unless CIBAUD says otherwise: what a terminal emulator's pty is set to anyway
    if ((k.c_cflag & CX_CBAUD) == CX_BOTHER || (((k.c_cflag >> CX_IBSHIFT) & CX_CBAUD) == CX_BOTHER)) {
        errno = EACCES;
        return -1;
    }
    if (syscall(SYS_ioctl, fd, CX_TCSETS + cmd, &k) != 0) return -1;
    errno = saved;
    return 0;
}

int isatty(int fd) {
    struct cx_ktermios2 k;
    int saved = errno;
    if (syscall(SYS_ioctl, fd, CX_TCGETS2, &k) == 0) return 1;
    if (errno != EACCES) return 0;
    if (syscall(SYS_ioctl, fd, CX_TCGETS, &k) == 0) {
        errno = saved;
        return 1;
    }
    return 0;
}

int __isatty(int fd) {
    return isatty(fd);
}

// glibc's ttyname_r() asks its own (internal) isatty() first, which the hook cannot replace: a
// terminal it does not recognize is found as the link of /proc/self/fd/N, checked like glibc
// checks it (the same device and inode as the descriptor)
int ttyname_r(int fd, char *buf, size_t buflen) {
    static int (*orig)(int, char *, size_t) = NULL;
    if (!orig) orig = (int (*)(int, char *, size_t))dlsym(RTLD_NEXT, "ttyname_r");
    int ret = orig ? orig(fd, buf, buflen) : ENOTTY;
    if (ret != ENOTTY && ret != EACCES) return ret;
    if (!isatty(fd)) return ENOTTY;
    char link[64];
    char path[PATH_MAX];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    ssize_t n = (ssize_t)syscall(SYS_readlinkat, AT_FDCWD, link, path, sizeof(path) - 1);
    if (n <= 0) return ENOTTY;
    path[n] = '\0';
    struct stat fst, pst;
    if (fstat(fd, &fst) != 0 || stat(path, &pst) != 0 || fst.st_rdev != pst.st_rdev || fst.st_ino != pst.st_ino) {
        return ENOTTY;
    }
    if ((size_t)n + 1 > buflen) return ERANGE;
    memcpy(buf, path, (size_t)n + 1);
    return 0;
}

char *ttyname(int fd) {
    static char name[PATH_MAX];
    int ret = ttyname_r(fd, name, sizeof(name));
    if (ret != 0) {
        errno = ret;
        return NULL;
    }
    return name;
}

#endif /* !CORTEX_HOST_TEST */
