// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Other file operations: access, chmod, unlink, mkdir, rename, readlink, extended attributes,
// links, times, truncate, statfs, the working directory, realpath and scandir.

#ifndef CORTEX_HOST_TEST

// Hook faccessat
static int cortex_faccessat(int dirfd, const char *pathname, int mode, int flags) {
    init_cortex_hook();
    if (!pathname) {
        errno = EFAULT;
        return -1;
    }

    struct stat st;
    int stat_flags = (flags & AT_SYMLINK_NOFOLLOW) ? AT_SYMLINK_NOFOLLOW : 0;
    if (fstatat(dirfd, pathname, &st, stat_flags) != 0) {
        return -1;
    }

    if (is_proc_version_path(pathname)) {
        if ((mode & W_OK) != 0 || (mode & X_OK) != 0) {
            errno = EACCES;
            return -1;
        }
        return 0;
    }

    if (mode == F_OK) {
        return 0;
    }

    // Writing is root's anywhere in the rootfs (files there are the app's own), but not where the
    // app cannot write at all: a read-only file system (Android's /system), or a file of another
    // user (/proc/cpuinfo, /sys). "test -w /proc/cpuinfo" was true, and programs that ask before
    // writing then failed at the write.
    if (mode & W_OK) {
        char wbuf[PATH_MAX];
        const char *target = rewrite_path_at(dirfd, pathname, wbuf, sizeof(wbuf));
        if (target && cortex_libc_syscall(SYS_faccessat, dirfd, target, W_OK) != 0) {
            int e = errno;
            if (e == EROFS || e == ETXTBSY) {
                errno = e;
                return -1;
            }
            if (e == EACCES) {
                struct stat real;
                ids_load_app();
                if (ow_real_fstatat(dirfd, target, &real, stat_flags) != 0 || real.st_uid != g_app_uid) {
                    errno = EACCES;
                    return -1;
                }
            }
        }
    }

    if (mode & X_OK) {
        if (S_ISDIR(st.st_mode)) return 0;
        if ((st.st_mode & 0111) != 0) return 0;
        if (strstr(pathname, "/bin/") || strstr(pathname, "/sbin/")) return 0;
        errno = EACCES;
        return -1;
    }

    return 0;
}

int faccessat(int dirfd, const char *pathname, int mode, int flags) {
    return CORTEX_KEEP_ERRNO(cortex_faccessat(dirfd, pathname, mode, flags));
}

int faccessat2(int dirfd, const char *pathname, int mode, int flags) {
    return faccessat(dirfd, pathname, mode, flags);
}

// Hook access
int access(const char *pathname, int mode) {
    return faccessat(AT_FDCWD, pathname, mode, 0);
}

// Hook euidaccess and eaccess
int euidaccess(const char *pathname, int mode) {
    return faccessat(AT_FDCWD, pathname, mode, AT_EACCESS);
}

int eaccess(const char *pathname, int mode) {
    return faccessat(AT_FDCWD, pathname, mode, AT_EACCESS);
}

// Hook chmod
static int cortex_chmod(const char *pathname, mode_t mode) {
    static int (*orig_chmod)(const char *, mode_t) = NULL;
    if (!orig_chmod) orig_chmod = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "chmod");
    if (!orig_chmod) return -1;
    char buf[PATH_MAX];
    const char *target = hl_before_attr(AT_FDCWD, rewrite_path(pathname, buf, sizeof(buf)), 0, mode, NULL, 0, buf);
    int ret = orig_chmod(target, mode);
    if (ret != 0 && ((mode & 06000) != 0 || errno == EPERM || errno == EACCES || errno == ENOSYS)) {
        ret = orig_chmod(target, mode & 01777);
    }
    if (ret != 0 && (errno == EPERM || errno == EACCES)) {
        errno = 0;
        return 0;
    }
    return ret;
}

int chmod(const char *pathname, mode_t mode) {
    return CORTEX_KEEP_ERRNO(cortex_chmod(pathname, mode));
}

// Hook fchmod
static int cortex_fchmod(int fd, mode_t mode) {
    static int (*orig_fchmod)(int, mode_t) = NULL;
    if (!orig_fchmod) orig_fchmod = (int (*)(int, mode_t))dlsym(RTLD_NEXT, "fchmod");
    if (!orig_fchmod) return -1;
    char own[PATH_MAX];
    if (hl_fd_before_attr(fd, mode, NULL, 0, own)) return chmod(own, mode);
    int ret = orig_fchmod(fd, mode);
    if (ret != 0 && ((mode & 06000) != 0 || errno == EPERM || errno == EACCES || errno == ENOSYS)) {
        ret = orig_fchmod(fd, mode & 01777);
    }
    if (ret != 0 && (errno == EPERM || errno == EACCES)) {
        errno = 0;
        return 0;
    }
    return ret;
}

int fchmod(int fd, mode_t mode) {
    return CORTEX_KEEP_ERRNO(cortex_fchmod(fd, mode));
}

// Hook fchmodat
static int cortex_fchmodat(int dirfd, const char *pathname, mode_t mode, int flags) {
    static int (*orig_fchmodat)(int, const char *, mode_t, int) = NULL;
    if (!orig_fchmodat) orig_fchmodat = (int (*)(int, const char *, mode_t, int))dlsym(RTLD_NEXT, "fchmodat");
    if (!orig_fchmodat) return -1;
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    target = hl_before_attr(dirfd, target, flags & AT_SYMLINK_NOFOLLOW, mode, NULL, 0, buf);
    int ret = orig_fchmodat(dirfd, target, mode, flags);
    if (ret != 0 && ((mode & 06000) != 0 || errno == EPERM || errno == EACCES || errno == ENOSYS)) {
        ret = orig_fchmodat(dirfd, target, mode & 01777, flags);
    }
    if (ret != 0 && (errno == EPERM || errno == EACCES)) {
        errno = 0;
        return 0;
    }
    return ret;
}

int fchmodat(int dirfd, const char *pathname, mode_t mode, int flags) {
    return CORTEX_KEEP_ERRNO(cortex_fchmodat(dirfd, pathname, mode, flags));
}

// Hook unlink
static int cortex_unlink(const char *pathname) {
    static int (*orig_unlink)(const char *) = NULL;
    if (!orig_unlink) orig_unlink = (int (*)(const char *))dlsym(RTLD_NEXT, "unlink");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    int mapped_socket = unlink_mapped_unix_socket(target);
    int shared_ret = 0;
    if (hl_unlink(AT_FDCWD, target, &shared_ret) &&
        (shared_ret == 0 || !refused_in_repaired_dir(AT_FDCWD, target) || hl_unlink(AT_FDCWD, target, &shared_ret))) return shared_ret;
    dev_t hl_dev = 0;
    ino_t hl_ino = 0;
    int hardlinked = lookup_emulated_hardlink_at(AT_FDCWD, target, &hl_dev, &hl_ino);
    uint64_t ow_dev = 0, ow_ino = 0;
    int owned = ow_key_at(AT_FDCWD, target, &ow_dev, &ow_ino);
    int ret = orig_unlink(target);
    if (ret != 0 && refused_in_repaired_dir(AT_FDCWD, target)) {
        // The name could not be looked up while its directory was closed
        hardlinked = lookup_emulated_hardlink_at(AT_FDCWD, target, &hl_dev, &hl_ino);
        ret = orig_unlink(target);
    }
    if (ret == 0 && hardlinked) unregister_emulated_hardlink(hl_dev, hl_ino);
    if (ret == 0 && owned) ow_forget(ow_dev, ow_ino);
    if (ret != 0 && errno == ENOENT && mapped_socket) return 0;
    return ret;
}

int unlink(const char *pathname) {
    return CORTEX_KEEP_ERRNO(cortex_unlink(pathname));
}

// Hook unlinkat
static int cortex_unlinkat(int dirfd, const char *pathname, int flags) {
    static int (*orig_unlinkat)(int, const char *, int) = NULL;
    if (!orig_unlinkat) orig_unlinkat = (int (*)(int, const char *, int))dlsym(RTLD_NEXT, "unlinkat");
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    dev_t hl_dev = 0;
    ino_t hl_ino = 0;
    int hardlinked = 0, mapped_socket = 0;
    if (target) {
        mapped_socket = unlink_mapped_unix_socket(target);
        int shared_ret = 0;
        if (!(flags & AT_REMOVEDIR) && hl_unlink(dirfd, target, &shared_ret) &&
            (shared_ret == 0 || !refused_in_repaired_dir(dirfd, target) || hl_unlink(dirfd, target, &shared_ret))) return shared_ret;
        hardlinked = lookup_emulated_hardlink_at(dirfd, target, &hl_dev, &hl_ino);
    }
    uint64_t ow_dev = 0, ow_ino = 0;
    int owned = ow_key_at(dirfd, target, &ow_dev, &ow_ino);
    int ret = orig_unlinkat ? orig_unlinkat(dirfd, target, flags) : -1;
    if (ret != 0 && orig_unlinkat && refused_in_repaired_dir(dirfd, target)) {
        hardlinked = target ? lookup_emulated_hardlink_at(dirfd, target, &hl_dev, &hl_ino) : 0;
        ret = orig_unlinkat(dirfd, target, flags);
    }
    if (ret == 0 && hardlinked) unregister_emulated_hardlink(hl_dev, hl_ino);
    if (ret == 0 && owned) ow_forget(ow_dev, ow_ino);
    if (ret != 0 && errno == ENOENT && mapped_socket) return 0;
    return ret;
}

int unlinkat(int dirfd, const char *pathname, int flags) {
    return CORTEX_KEEP_ERRNO(cortex_unlinkat(dirfd, pathname, flags));
}

// Hook rmdir
static int cortex_rmdir(const char *pathname) {
    static int (*orig_rmdir)(const char *) = NULL;
    if (!orig_rmdir) orig_rmdir = (int (*)(const char *))dlsym(RTLD_NEXT, "rmdir");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    uint64_t ow_dev = 0, ow_ino = 0;
    int owned = ow_key_at(AT_FDCWD, target, &ow_dev, &ow_ino);
    int ret = orig_rmdir(target);
    if (ret != 0 && refused_in_repaired_dir(AT_FDCWD, target)) ret = orig_rmdir(target);
    if (ret == 0 && owned) ow_forget(ow_dev, ow_ino);
    return ret;
}

int rmdir(const char *pathname) {
    return CORTEX_KEEP_ERRNO(cortex_rmdir(pathname));
}

// The app is root for the programs it runs, and root enters and writes every directory whatever its
// mode; the app does not. dpkg makes each new directory with mode 0 and sets the mode a moment later,
// and a chmod that fails is reported as done (see chmod), which left directories nobody could put a
// file in: "Permission denied" in /usr/share/applications and others (#44). So a directory always
// keeps its owner's read, write and search rights.
#define NEW_DIR_OWNER_RIGHTS S_IRWXU

// Hook mkdir
static int cortex_mkdir(const char *pathname, mode_t mode) {
    static int (*orig_mkdir)(const char *, mode_t) = NULL;
    if (!orig_mkdir) orig_mkdir = (int (*)(const char *, mode_t))dlsym(RTLD_NEXT, "mkdir");
    char buf[PATH_MAX];
    const char *target = rewrite_path(pathname, buf, sizeof(buf));
    int ret = orig_mkdir(target, mode | NEW_DIR_OWNER_RIGHTS);
    if (ret != 0 && refused_in_repaired_dir(AT_FDCWD, target)) ret = orig_mkdir(target, mode | NEW_DIR_OWNER_RIGHTS);
    if (ret == 0) ow_record_new_at(AT_FDCWD, target, AT_SYMLINK_NOFOLLOW);
    return ret;
}

int mkdir(const char *pathname, mode_t mode) {
    return CORTEX_KEEP_ERRNO(cortex_mkdir(pathname, mode));
}

// Hook mkdirat
static int cortex_mkdirat(int dirfd, const char *pathname, mode_t mode) {
    static int (*orig_mkdirat)(int, const char *, mode_t) = NULL;
    if (!orig_mkdirat) orig_mkdirat = (int (*)(int, const char *, mode_t))dlsym(RTLD_NEXT, "mkdirat");
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    int ret = orig_mkdirat(dirfd, target, mode | NEW_DIR_OWNER_RIGHTS);
    if (ret != 0 && refused_in_repaired_dir(dirfd, target)) ret = orig_mkdirat(dirfd, target, mode | NEW_DIR_OWNER_RIGHTS);
    if (ret == 0) ow_record_new_at(dirfd, target, AT_SYMLINK_NOFOLLOW);
    return ret;
}

int mkdirat(int dirfd, const char *pathname, mode_t mode) {
    return CORTEX_KEEP_ERRNO(cortex_mkdirat(dirfd, pathname, mode));
}

// Hook inotify_add_watch
int inotify_add_watch(int fd, const char *pathname, uint32_t mask) {
    static int (*orig_inotify_add_watch)(int, const char *, uint32_t) = NULL;
    if (!orig_inotify_add_watch) orig_inotify_add_watch = (int (*)(int, const char *, uint32_t))dlsym(RTLD_NEXT, "inotify_add_watch");
    if (!pathname) return -1;
    char buf[PATH_MAX];
    const char *target = hl_to_read(AT_FDCWD, rewrite_path(pathname, buf, sizeof(buf)), 0, buf);
    // A name that is not there is ENOENT, as the kernel says: a directory of that name was made
    // instead, and the program's own file of that name could then not be written (EISDIR)
    return orig_inotify_add_watch ? orig_inotify_add_watch(fd, target, mask) : -1;
}

// The rename of a name of a shared file, or of what may contain one (shared_links.c); 0 when it is another. owned
// and the two after it: what is recorded as the owner of the file that is replaced.
static int cortex_rename_shared(int olddirfd, const char *target_old, int newdirfd, const char *target_new, unsigned int flags,
                                int owned, uint64_t ow_dev, uint64_t ow_ino, int *ret) {
    int replaced = 0;
    if (!hl_rename(olddirfd, target_old, newdirfd, target_new, flags, ret, &replaced)) return 0;
    if (*ret != 0 && errno == EACCES) {
        int fixed_old = refused_in_repaired_dir(olddirfd, target_old);
        errno = EACCES;
        int fixed_new = refused_in_repaired_dir(newdirfd, target_new);
        errno = EACCES;
        if ((fixed_old || fixed_new) && !hl_rename(olddirfd, target_old, newdirfd, target_new, flags, ret, &replaced)) return 0;
    }
    if (*ret == 0 && replaced && owned) ow_forget(ow_dev, ow_ino);
    return 1;
}

// Hook rename
static int cortex_rename(const char *oldpath, const char *newpath) {
    static int (*orig_rename)(const char *, const char *) = NULL;
    if (!orig_rename) orig_rename = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    char buf1[PATH_MAX];
    char buf2[PATH_MAX];
    const char *target_old = rewrite_path(oldpath, buf1, sizeof(buf1));
    const char *target_new = rewrite_path(newpath, buf2, sizeof(buf2));
    dev_t hl_dev = 0;
    ino_t hl_ino = 0;
    int hardlinked = lookup_emulated_hardlink_at(AT_FDCWD, target_new, &hl_dev, &hl_ino);
    uint64_t ow_dev = 0, ow_ino = 0;
    int owned = ow_key_at(AT_FDCWD, target_new, &ow_dev, &ow_ino);
    int ret = 0;
    if (cortex_rename_shared(AT_FDCWD, target_old, AT_FDCWD, target_new, 0, owned, ow_dev, ow_ino, &ret)) return ret;
    ret = orig_rename(target_old, target_new);
    if (ret != 0 && errno == EACCES) {
        // Both directories: the old name is taken out of one, the new put in the other
        int refused = errno;
        int fixed_old = refused_in_repaired_dir(AT_FDCWD, target_old);
        errno = refused;
        int fixed_new = refused_in_repaired_dir(AT_FDCWD, target_new);
        if (fixed_old || fixed_new) {
            hardlinked = lookup_emulated_hardlink_at(AT_FDCWD, target_new, &hl_dev, &hl_ino);
            ret = orig_rename(target_old, target_new);
        }
    }
    if (ret == 0 && hardlinked) unregister_emulated_hardlink(hl_dev, hl_ino);
    if (ret == 0 && owned) ow_forget(ow_dev, ow_ino);
    return ret;
}

int rename(const char *oldpath, const char *newpath) {
    return CORTEX_KEEP_ERRNO(cortex_rename(oldpath, newpath));
}

// Hook renameat
static int cortex_renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath) {
    static int (*orig_renameat)(int, const char *, int, const char *) = NULL;
    if (!orig_renameat) orig_renameat = (int (*)(int, const char *, int, const char *))dlsym(RTLD_NEXT, "renameat");
    char buf1[PATH_MAX];
    char buf2[PATH_MAX];
    const char *target_old = rewrite_path_at(olddirfd, oldpath, buf1, sizeof(buf1));
    const char *target_new = rewrite_path_at(newdirfd, newpath, buf2, sizeof(buf2));
    dev_t hl_dev = 0;
    ino_t hl_ino = 0;
    int hardlinked = lookup_emulated_hardlink_at(newdirfd, target_new, &hl_dev, &hl_ino);
    uint64_t ow_dev = 0, ow_ino = 0;
    int owned = ow_key_at(newdirfd, target_new, &ow_dev, &ow_ino);
    int ret = 0;
    if (cortex_rename_shared(olddirfd, target_old, newdirfd, target_new, 0, owned, ow_dev, ow_ino, &ret)) return ret;
    ret = orig_renameat(olddirfd, target_old, newdirfd, target_new);
    if (ret != 0 && errno == EACCES) {
        int refused = errno;
        int fixed_old = refused_in_repaired_dir(olddirfd, target_old);
        errno = refused;
        int fixed_new = refused_in_repaired_dir(newdirfd, target_new);
        if (fixed_old || fixed_new) {
            hardlinked = lookup_emulated_hardlink_at(newdirfd, target_new, &hl_dev, &hl_ino);
            ret = orig_renameat(olddirfd, target_old, newdirfd, target_new);
        }
    }
    if (ret == 0 && hardlinked) unregister_emulated_hardlink(hl_dev, hl_ino);
    if (ret == 0 && owned) ow_forget(ow_dev, ow_ino);
    return ret;
}

int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath) {
    return CORTEX_KEEP_ERRNO(cortex_renameat(olddirfd, oldpath, newdirfd, newpath));
}

// renameat2() where the kernel or the file system has none (ENOSYS, or EINVAL for the flag on
// FUSE and old kernels): RENAME_NOREPLACE as a check and a rename, the other flags refused. The
// flags were dropped, and "mv -n" replaced the file it was told to keep.
static int renameat2_fallback(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
    if (flags == 0) return renameat(olddirfd, oldpath, newdirfd, newpath);
    if (flags != RENAME_NOREPLACE) {
        errno = EINVAL;
        return -1;
    }
    struct stat st;
    if (fstatat(newdirfd, newpath, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        errno = EEXIST;
        return -1;
    }
    if (errno != ENOENT) return -1;
    return renameat(olddirfd, oldpath, newdirfd, newpath);
}

// Hook renameat2
static int cortex_renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
    static int (*orig_renameat2)(int, const char *, int, const char *, unsigned int) = NULL;
    if (!orig_renameat2) {
        orig_renameat2 = (int (*)(int, const char *, int, const char *, unsigned int))dlsym(RTLD_NEXT, "renameat2");
        if (!orig_renameat2) return renameat2_fallback(olddirfd, oldpath, newdirfd, newpath, flags);
    }
    char buf1[PATH_MAX];
    char buf2[PATH_MAX];
    const char *target_old = rewrite_path_at(olddirfd, oldpath, buf1, sizeof(buf1));
    const char *target_new = rewrite_path_at(newdirfd, newpath, buf2, sizeof(buf2));
    dev_t hl_dev = 0;
    ino_t hl_ino = 0;
    // RENAME_EXCHANGE keeps both files, so nothing is replaced.
    int hardlinked = !(flags & RENAME_EXCHANGE) && lookup_emulated_hardlink_at(newdirfd, target_new, &hl_dev, &hl_ino);
    uint64_t ow_dev = 0, ow_ino = 0;
    int owned = !(flags & RENAME_EXCHANGE) && ow_key_at(newdirfd, target_new, &ow_dev, &ow_ino);
    int ret = 0;
    if (cortex_rename_shared(olddirfd, target_old, newdirfd, target_new, flags, owned, ow_dev, ow_ino, &ret)) return ret;
    ret = orig_renameat2(olddirfd, target_old, newdirfd, target_new, flags);
    if (ret != 0 && errno == EACCES) {
        int refused = errno;
        int fixed_old = refused_in_repaired_dir(olddirfd, target_old);
        errno = refused;
        int fixed_new = refused_in_repaired_dir(newdirfd, target_new);
        if (fixed_old || fixed_new) {
            hardlinked = !(flags & RENAME_EXCHANGE) && lookup_emulated_hardlink_at(newdirfd, target_new, &hl_dev, &hl_ino);
            ret = orig_renameat2(olddirfd, target_old, newdirfd, target_new, flags);
        }
    }
    if (ret != 0 && flags == RENAME_NOREPLACE && (errno == ENOSYS || errno == EINVAL)) {
        // renameat() below keeps the tables of the hardlinks and owners itself
        return renameat2_fallback(olddirfd, oldpath, newdirfd, newpath, flags);
    }
    if (ret == 0 && hardlinked) unregister_emulated_hardlink(hl_dev, hl_ino);
    if (ret == 0 && owned) ow_forget(ow_dev, ow_ino);
    return ret;
}

int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
    return CORTEX_KEEP_ERRNO(cortex_renameat2(olddirfd, oldpath, newdirfd, newpath, flags));
}

// A target the hook rewrites is longer as the kernel stores it (it starts with the rootfs path). Read
// straight into a small buffer, it was cut off before it was rewritten, and the shorter result told
// the caller it had all of it: coreutils' readlink, which starts with 64 bytes, printed
// "/usr/share/postgresql/16/man/man7/ALTER_TEXT_SEA". A buffer smaller than any path is filled from
// one that is not, and cut off afterwards, as the kernel does it (the whole size: the caller asks again).
static ssize_t readlink_into(char *buf, size_t bufsiz, const char *full, ssize_t len) {
    if (len < 0) return len;
    size_t n = (size_t)len < bufsiz ? (size_t)len : bufsiz;
    memcpy(buf, full, n);
    return (ssize_t)n;
}

// Hook readlink
static ssize_t cortex_readlink(const char *pathname, char *buf, size_t bufsiz) {
    // as the kernel answers it (the target is read into a buffer of the hook's own below)
    if (bufsiz == 0) {
        errno = EINVAL;
        return -1;
    }
    if (is_proc_self_exe(pathname)) {
        ssize_t exe_len = handle_proc_self_exe(buf, bufsiz);
        if (exe_len >= 0) return exe_len;
    } else {
        ssize_t exe_len = handle_proc_pid_exe(pathname, buf, bufsiz);
        if (exe_len >= 0) return exe_len;
    }
    static ssize_t (*orig_readlink)(const char *, char *, size_t) = NULL;
    if (!orig_readlink) orig_readlink = (ssize_t (*)(const char *, char *, size_t))dlsym(RTLD_NEXT, "readlink");
    char pbuf[PATH_MAX];
    const char *target = rewrite_path(pathname, pbuf, sizeof(pbuf));
    char full[PATH_MAX];
    char *into = bufsiz < sizeof(full) ? full : buf;
    size_t into_size = bufsiz < sizeof(full) ? sizeof(full) : bufsiz;
    ssize_t ret = orig_readlink ? orig_readlink(target, into, into_size) : -1;
    if (ret < 0 && errno == ENOENT) {
        char alt[PATH_MAX];
        const char *retry = usrmerge_retry_path(target, alt, sizeof(alt));
        if (retry) ret = orig_readlink(retry, into, into_size);
    }
    ret = postprocess_readlink(pathname, into, ret, into_size);
    return into == buf ? ret : readlink_into(buf, bufsiz, full, ret);
}

ssize_t readlink(const char *pathname, char *buf, size_t bufsiz) {
    return CORTEX_KEEP_ERRNO(cortex_readlink(pathname, buf, bufsiz));
}

// Hook readlinkat
static ssize_t cortex_readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsiz) {
    // as the kernel answers it (the target is read into a buffer of the hook's own below)
    if (bufsiz == 0) {
        errno = EINVAL;
        return -1;
    }
    if (is_proc_self_exe(pathname)) {
        ssize_t exe_len = handle_proc_self_exe(buf, bufsiz);
        if (exe_len >= 0) return exe_len;
    } else if (dirfd == AT_FDCWD || (pathname && pathname[0] == '/')) {
        ssize_t exe_len = handle_proc_pid_exe(pathname, buf, bufsiz);
        if (exe_len >= 0) return exe_len;
    }
    static ssize_t (*orig_readlinkat)(int, const char *, char *, size_t) = NULL;
    if (!orig_readlinkat) orig_readlinkat = (ssize_t (*)(int, const char *, char *, size_t))dlsym(RTLD_NEXT, "readlinkat");
    char pbuf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, pathname, pbuf, sizeof(pbuf));
    char full[PATH_MAX];
    char *into = bufsiz < sizeof(full) ? full : buf;
    size_t into_size = bufsiz < sizeof(full) ? sizeof(full) : bufsiz;
    ssize_t ret = orig_readlinkat ? orig_readlinkat(dirfd, target, into, into_size) : -1;
    if (ret < 0 && errno == ENOENT && pathname && pathname[0] == '/') {
        char alt[PATH_MAX];
        const char *retry = usrmerge_retry_path(target, alt, sizeof(alt));
        if (retry) ret = orig_readlinkat(dirfd, retry, into, into_size);
    }
    ret = postprocess_readlink(pathname, into, ret, into_size);
    return into == buf ? ret : readlink_into(buf, bufsiz, full, ret);
}

ssize_t readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsiz) {
    return CORTEX_KEEP_ERRNO(cortex_readlinkat(dirfd, pathname, buf, bufsiz));
}

// Fortified readlink variants used by dpkg / update-alternatives
ssize_t __readlink_chk(const char *pathname, char *buf, size_t bufsiz, size_t buflen) {
    return readlink(pathname, buf, bufsiz);
}

ssize_t __readlinkat_chk(int dirfd, const char *pathname, char *buf, size_t bufsiz, size_t buflen) {
    return readlinkat(dirfd, pathname, buf, bufsiz);
}

// Ubuntu's programs find Android's SELinux (enforcing) through libselinux and then ask its policy
// questions it has no answers for. The one that mattered: PAM's pam_rootok, which lets root
// change its own entries, asks "may this user be root" and was refused, so chfn, chsh and
// `adduser --gecos` (the installation of PostgreSQL) failed with "PAM: Authentication failure".
// Ubuntu does not use SELinux, so for its programs it is off, as its labels are hidden below.
int is_selinux_enabled(void) { return 0; }

// Extended attributes take the same paths as stat(). Without these hooks coreutils read
// security.selinux with the Ubuntu path itself: `ls -l` printed an error line for every file
// Android lacks (/etc/os-release) and showed Android's own label for the ones it has
// (/etc/passwd). Ubuntu does not use SELinux, so its label is hidden altogether: `ls -l` looks as
// on Ubuntu and cp/tar/rsync do not try to copy Android's labels.
//
// File capabilities (security.capability, what setcap writes) are the kernel's to give, and Android's
// refuses an app. Root of Cortex has them recorded in an attribute of the app's own instead, as
// chown() records owners: a package whose installation sets one ended with "Failed to set
// capabilities on file: Operation not permitted" and stayed half installed (snapd). A program with
// capabilities recorded gets none of them, but setcap, getcap and `setcap -r` answer as on Ubuntu.
static const char k_caps_xattr[] = "security.capability";
#define CORTEX_CAPS_XATTR "user.cortex.caps"

static int is_caps_xattr(const char *name) {
    return name != NULL && strcmp(name, k_caps_xattr) == 0;
}

// Whether a call of root's on name just failed because the kernel gives an app no capabilities
static int caps_refused_root(const char *name) {
    return is_caps_xattr(name) && (errno == EPERM || errno == EACCES) && ids_now()->e == 0;
}

// The answer to setting them, given the one to recording them: done, except that the kernel's own
// answers to XATTR_CREATE and XATTR_REPLACE are kept. (No record on a file system without such
// attributes, or for a file its owner may not write: done all the same, as chown() is.)
static int caps_recorded(int ret) {
    return ret != 0 && errno != EEXIST && errno != ENODATA ? 0 : ret;
}

ssize_t getxattr(const char *path, const char *name, void *value, size_t size) {
    static ssize_t (*orig_getxattr)(const char *, const char *, void *, size_t) = NULL;
    if (!orig_getxattr) orig_getxattr = (ssize_t (*)(const char *, const char *, void *, size_t))dlsym(RTLD_NEXT, "getxattr");
    if (is_selinux_xattr(name)) {
        errno = ENODATA;
        return -1;
    }
    char pbuf[PATH_MAX];
    path = hl_to_read(AT_FDCWD, rewrite_path(path, pbuf, sizeof(pbuf)), 0, pbuf);
    ssize_t ret = orig_getxattr ? orig_getxattr(path, name, value, size) : -1;
    if (ret < 0 && errno == ENODATA && is_caps_xattr(name)) ret = orig_getxattr(path, CORTEX_CAPS_XATTR, value, size);
    return ret;
}

ssize_t lgetxattr(const char *path, const char *name, void *value, size_t size) {
    static ssize_t (*orig_lgetxattr)(const char *, const char *, void *, size_t) = NULL;
    if (!orig_lgetxattr) orig_lgetxattr = (ssize_t (*)(const char *, const char *, void *, size_t))dlsym(RTLD_NEXT, "lgetxattr");
    if (is_selinux_xattr(name)) {
        errno = ENODATA;
        return -1;
    }
    char pbuf[PATH_MAX];
    path = hl_to_read(AT_FDCWD, rewrite_path(path, pbuf, sizeof(pbuf)), 1, pbuf);
    ssize_t ret = orig_lgetxattr ? orig_lgetxattr(path, name, value, size) : -1;
    if (ret < 0 && errno == ENODATA && is_caps_xattr(name)) ret = orig_lgetxattr(path, CORTEX_CAPS_XATTR, value, size);
    return ret;
}

ssize_t listxattr(const char *path, char *list, size_t size) {
    static ssize_t (*orig_listxattr)(const char *, char *, size_t) = NULL;
    if (!orig_listxattr) orig_listxattr = (ssize_t (*)(const char *, char *, size_t))dlsym(RTLD_NEXT, "listxattr");
    char pbuf[PATH_MAX];
    ssize_t ret = orig_listxattr ? orig_listxattr(hl_to_read(AT_FDCWD, rewrite_path(path, pbuf, sizeof(pbuf)), 0, pbuf), list, size) : -1;
    return size > 0 ? drop_selinux_xattr(list, ret) : ret;
}

ssize_t llistxattr(const char *path, char *list, size_t size) {
    static ssize_t (*orig_llistxattr)(const char *, char *, size_t) = NULL;
    if (!orig_llistxattr) orig_llistxattr = (ssize_t (*)(const char *, char *, size_t))dlsym(RTLD_NEXT, "llistxattr");
    char pbuf[PATH_MAX];
    ssize_t ret = orig_llistxattr ? orig_llistxattr(hl_to_read(AT_FDCWD, rewrite_path(path, pbuf, sizeof(pbuf)), 1, pbuf), list, size) : -1;
    return size > 0 ? drop_selinux_xattr(list, ret) : ret;
}

ssize_t fgetxattr(int fd, const char *name, void *value, size_t size) {
    static ssize_t (*orig_fgetxattr)(int, const char *, void *, size_t) = NULL;
    if (!orig_fgetxattr) orig_fgetxattr = (ssize_t (*)(int, const char *, void *, size_t))dlsym(RTLD_NEXT, "fgetxattr");
    if (is_selinux_xattr(name)) {
        errno = ENODATA;
        return -1;
    }
    ssize_t ret = orig_fgetxattr ? orig_fgetxattr(fd, name, value, size) : -1;
    if (ret < 0 && errno == ENODATA && is_caps_xattr(name)) ret = orig_fgetxattr(fd, CORTEX_CAPS_XATTR, value, size);
    return ret;
}

ssize_t flistxattr(int fd, char *list, size_t size) {
    static ssize_t (*orig_flistxattr)(int, char *, size_t) = NULL;
    if (!orig_flistxattr) orig_flistxattr = (ssize_t (*)(int, char *, size_t))dlsym(RTLD_NEXT, "flistxattr");
    ssize_t ret = orig_flistxattr ? orig_flistxattr(fd, list, size) : -1;
    return size > 0 ? drop_selinux_xattr(list, ret) : ret;
}

int setxattr(const char *path, const char *name, const void *value, size_t size, int flags) {
    static int (*orig_setxattr)(const char *, const char *, const void *, size_t, int) = NULL;
    if (!orig_setxattr) orig_setxattr = (int (*)(const char *, const char *, const void *, size_t, int))dlsym(RTLD_NEXT, "setxattr");
    char pbuf[PATH_MAX];
    path = hl_before_change(AT_FDCWD, rewrite_path(path, pbuf, sizeof(pbuf)), 0, pbuf);
    int saved_errno = errno;
    int ret = orig_setxattr ? orig_setxattr(path, name, value, size, flags) : -1;
    if (ret != 0 && caps_refused_root(name)) {
        ret = caps_recorded(orig_setxattr(path, CORTEX_CAPS_XATTR, value, size, flags));
        if (ret == 0) errno = saved_errno;
    }
    return ret;
}

int lsetxattr(const char *path, const char *name, const void *value, size_t size, int flags) {
    static int (*orig_lsetxattr)(const char *, const char *, const void *, size_t, int) = NULL;
    if (!orig_lsetxattr) orig_lsetxattr = (int (*)(const char *, const char *, const void *, size_t, int))dlsym(RTLD_NEXT, "lsetxattr");
    char pbuf[PATH_MAX];
    path = hl_before_change(AT_FDCWD, rewrite_path(path, pbuf, sizeof(pbuf)), 1, pbuf);
    int saved_errno = errno;
    int ret = orig_lsetxattr ? orig_lsetxattr(path, name, value, size, flags) : -1;
    if (ret != 0 && caps_refused_root(name)) {
        ret = caps_recorded(orig_lsetxattr(path, CORTEX_CAPS_XATTR, value, size, flags));
        if (ret == 0) errno = saved_errno;
    }
    return ret;
}

int fsetxattr(int fd, const char *name, const void *value, size_t size, int flags) {
    static int (*orig_fsetxattr)(int, const char *, const void *, size_t, int) = NULL;
    if (!orig_fsetxattr) orig_fsetxattr = (int (*)(int, const char *, const void *, size_t, int))dlsym(RTLD_NEXT, "fsetxattr");
    char own[PATH_MAX];
    if (hl_fd_before_change(fd, own)) return setxattr(own, name, value, size, flags);
    int saved_errno = errno;
    int ret = orig_fsetxattr ? orig_fsetxattr(fd, name, value, size, flags) : -1;
    if (ret != 0 && caps_refused_root(name)) {
        ret = caps_recorded(orig_fsetxattr(fd, CORTEX_CAPS_XATTR, value, size, flags));
        if (ret == 0) errno = saved_errno;
    }
    return ret;
}

int removexattr(const char *path, const char *name) {
    static int (*orig_removexattr)(const char *, const char *) = NULL;
    if (!orig_removexattr) orig_removexattr = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "removexattr");
    char pbuf[PATH_MAX];
    path = hl_before_change(AT_FDCWD, rewrite_path(path, pbuf, sizeof(pbuf)), 0, pbuf);
    int saved_errno = errno;
    int ret = orig_removexattr ? orig_removexattr(path, name) : -1;
    if (ret != 0 && caps_refused_root(name)) {
        ret = orig_removexattr(path, CORTEX_CAPS_XATTR);
        if (ret == 0) errno = saved_errno;
    }
    return ret;
}

int lremovexattr(const char *path, const char *name) {
    static int (*orig_lremovexattr)(const char *, const char *) = NULL;
    if (!orig_lremovexattr) orig_lremovexattr = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "lremovexattr");
    char pbuf[PATH_MAX];
    path = hl_before_change(AT_FDCWD, rewrite_path(path, pbuf, sizeof(pbuf)), 1, pbuf);
    int saved_errno = errno;
    int ret = orig_lremovexattr ? orig_lremovexattr(path, name) : -1;
    if (ret != 0 && caps_refused_root(name)) {
        ret = orig_lremovexattr(path, CORTEX_CAPS_XATTR);
        if (ret == 0) errno = saved_errno;
    }
    return ret;
}

int fremovexattr(int fd, const char *name) {
    static int (*orig_fremovexattr)(int, const char *) = NULL;
    if (!orig_fremovexattr) orig_fremovexattr = (int (*)(int, const char *))dlsym(RTLD_NEXT, "fremovexattr");
    int saved_errno = errno;
    int ret = orig_fremovexattr ? orig_fremovexattr(fd, name) : -1;
    if (ret != 0 && caps_refused_root(name)) {
        ret = orig_fremovexattr(fd, CORTEX_CAPS_XATTR);
        if (ret == 0) errno = saved_errno;
    }
    return ret;
}

// Hook symlink
static int cortex_symlink(const char *target, const char *linkpath) {
    static int (*orig_symlink)(const char *, const char *) = NULL;
    if (!orig_symlink) orig_symlink = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "symlink");
    char pbuf[PATH_MAX], tbuf[PATH_MAX];
    const char *newlink = rewrite_path(linkpath, pbuf, sizeof(pbuf));
    const char *newtarget = (target && target[0] == '/') ? rewrite_path(target, tbuf, sizeof(tbuf)) : target;
    int ret = orig_symlink ? orig_symlink(newtarget, newlink) : -1;
    if (ret != 0 && orig_symlink && refused_in_repaired_dir(AT_FDCWD, newlink)) ret = orig_symlink(newtarget, newlink);
    if (ret == 0) ow_record_new_at(AT_FDCWD, newlink, AT_SYMLINK_NOFOLLOW);
    return ret;
}

int symlink(const char *target, const char *linkpath) {
    return CORTEX_KEEP_ERRNO(cortex_symlink(target, linkpath));
}

// Hook symlinkat
static int cortex_symlinkat(const char *target, int newdirfd, const char *linkpath) {
    static int (*orig_symlinkat)(const char *, int, const char *) = NULL;
    if (!orig_symlinkat) orig_symlinkat = (int (*)(const char *, int, const char *))dlsym(RTLD_NEXT, "symlinkat");
    char pbuf[PATH_MAX], tbuf[PATH_MAX];
    const char *newlink = (linkpath && linkpath[0] == '/') ? rewrite_path(linkpath, pbuf, sizeof(pbuf)) : linkpath;
    const char *newtarget = (target && target[0] == '/') ? rewrite_path(target, tbuf, sizeof(tbuf)) : target;
    int ret = orig_symlinkat ? orig_symlinkat(newtarget, newdirfd, newlink) : -1;
    if (ret != 0 && orig_symlinkat && refused_in_repaired_dir(newdirfd, newlink)) ret = orig_symlinkat(newtarget, newdirfd, newlink);
    if (ret == 0) ow_record_new_at(newdirfd, newlink, AT_SYMLINK_NOFOLLOW);
    return ret;
}

int symlinkat(const char *target, int newdirfd, const char *linkpath) {
    return CORTEX_KEEP_ERRNO(cortex_symlinkat(target, newdirfd, linkpath));
}

// Hook linkat
static int cortex_linkat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags) {
    static int (*orig_linkat)(int, const char *, int, const char *, int) = NULL;
    if (!orig_linkat) orig_linkat = (int (*)(int, const char *, int, const char *, int))dlsym(RTLD_NEXT, "linkat");
    char obuf[PATH_MAX], nbuf[PATH_MAX];
    const char *rold = rewrite_path_at(olddirfd, oldpath, obuf, sizeof(obuf));
    const char *rnew = rewrite_path_at(newdirfd, newpath, nbuf, sizeof(nbuf));
    int ret = orig_linkat ? orig_linkat(olddirfd, rold, newdirfd, rnew, flags) : -1;
    if (ret != 0 && orig_linkat && refused_in_repaired_dir(newdirfd, rnew)) ret = orig_linkat(olddirfd, rold, newdirfd, rnew, flags);
    if (ret != 0 && (errno == EXDEV || errno == EPERM || errno == EACCES || errno == ENOTSUP || errno == ENOSYS)) {
        ret = cortex_emulate_hardlinkat_flags(olddirfd, rold, newdirfd, rnew, flags);
    }
    return ret;
}

int linkat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags) {
    return CORTEX_KEEP_ERRNO(cortex_linkat(olddirfd, oldpath, newdirfd, newpath, flags));
}

// Hook link
int link(const char *oldpath, const char *newpath) {
    return linkat(AT_FDCWD, oldpath, AT_FDCWD, newpath, 0);
}

static const struct timespec *timeval_times(const struct timeval times[2], struct timespec out[2]) {
    for (int i = 0; i < 2; i++) {
        out[i].tv_sec = times ? times[i].tv_sec : 0;
        out[i].tv_nsec = times ? times[i].tv_usec * 1000 : 0;
    }
    return out;
}

// Hook utime / utimes / lutimes / futimesat / utimensat, and futimens / futimes for a descriptor of one of
// the names of a shared file (shared_links.c)
int futimens(int fd, const struct timespec times[2]) {
    static int (*orig_futimens)(int, const struct timespec[2]) = NULL;
    if (!orig_futimens) orig_futimens = (int (*)(int, const struct timespec[2]))cortex_next((void *)futimens, "futimens");
    static const struct timespec now[2];
    char own[PATH_MAX];
    if (hl_fd_before_attr(fd, 0, times ? times : now, !times, own)) return utimensat(AT_FDCWD, own, times, 0);
    return orig_futimens ? orig_futimens(fd, times) : -1;
}

int futimes(int fd, const struct timeval times[2]) {
    static int (*orig_futimes)(int, const struct timeval[2]) = NULL;
    if (!orig_futimes) orig_futimes = (int (*)(int, const struct timeval[2]))cortex_next((void *)futimes, "futimes");
    struct timespec ts[2];
    char own[PATH_MAX];
    if (hl_fd_before_attr(fd, 0, timeval_times(times, ts), !times, own)) return utimes(own, times);
    return orig_futimes ? orig_futimes(fd, times) : -1;
}

int utime(const char *filename, const struct utimbuf *times) {
    static int (*orig_utime)(const char *, const struct utimbuf *) = NULL;
    if (!orig_utime) orig_utime = (int (*)(const char *, const struct utimbuf *))cortex_next((void *)utime, "utime");
    char buf[PATH_MAX];
    const struct timespec ts[2] = { { times ? times->actime : 0, 0 }, { times ? times->modtime : 0, 0 } };
    const char *target = hl_before_attr(AT_FDCWD, rewrite_path(filename, buf, sizeof(buf)), 0, 0, ts, !times, buf);
    return orig_utime ? orig_utime(target, times) : -1;
}

int utimes(const char *filename, const struct timeval times[2]) {
    static int (*orig_utimes)(const char *, const struct timeval[2]) = NULL;
    if (!orig_utimes) orig_utimes = (int (*)(const char *, const struct timeval[2]))cortex_next((void *)utimes, "utimes");
    char buf[PATH_MAX];
    struct timespec ts[2];
    const char *target = hl_before_attr(AT_FDCWD, rewrite_path(filename, buf, sizeof(buf)), 0, 0, timeval_times(times, ts), !times, buf);
    return orig_utimes ? orig_utimes(target, times) : -1;
}

int lutimes(const char *filename, const struct timeval times[2]) {
    static int (*orig_lutimes)(const char *, const struct timeval[2]) = NULL;
    if (!orig_lutimes) orig_lutimes = (int (*)(const char *, const struct timeval[2]))cortex_next((void *)lutimes, "lutimes");
    char buf[PATH_MAX];
    struct timespec ts[2];
    const char *target = hl_before_attr(AT_FDCWD, rewrite_path(filename, buf, sizeof(buf)), 1, 0, timeval_times(times, ts), !times, buf);
    return orig_lutimes ? orig_lutimes(target, times) : -1;
}

int futimesat(int dirfd, const char *pathname, const struct timeval times[2]) {
    static int (*orig_futimesat)(int, const char *, const struct timeval[2]) = NULL;
    if (!orig_futimesat) orig_futimesat = (int (*)(int, const char *, const struct timeval[2]))cortex_next((void *)futimesat, "futimesat");
    char buf[PATH_MAX];
    struct timespec ts[2];
    const char *target = hl_before_attr(dirfd, rewrite_path_at(dirfd, pathname, buf, sizeof(buf)), 0, 0, timeval_times(times, ts), !times, buf);
    return orig_futimesat ? orig_futimesat(dirfd, target, times) : -1;
}

int utimensat(int dirfd, const char *pathname, const struct timespec times[2], int flags) {
    static int (*orig_utimensat)(int, const char *, const struct timespec[2], int) = NULL;
    if (!orig_utimensat) orig_utimensat = (int (*)(int, const char *, const struct timespec[2], int))cortex_next((void *)utimensat, "utimensat");
    char buf[PATH_MAX];
    static const struct timespec now[2];
    const char *target = rewrite_path_at(dirfd, pathname, buf, sizeof(buf));
    if (target && target[0] != '\0') target = hl_before_attr(dirfd, target, flags & AT_SYMLINK_NOFOLLOW, 0, times ? times : now, !times, buf);
    return orig_utimensat ? orig_utimensat(dirfd, target, times, flags) : -1;
}

// Hook truncate
int truncate(const char *path, off_t length) {
    static int (*orig_truncate)(const char *, off_t) = NULL;
    if (!orig_truncate) orig_truncate = (int (*)(const char *, off_t))cortex_next((void *)truncate, "truncate");
    char buf[PATH_MAX];
    const char *target = hl_before_change(AT_FDCWD, rewrite_path(path, buf, sizeof(buf)), 0, buf);
    return orig_truncate(target, length);
}

// Hook statfs / statfs64 / statvfs / statvfs64
int statfs(const char *path, struct statfs *buf) {
    static int (*orig_statfs)(const char *, struct statfs *) = NULL;
    if (!orig_statfs) orig_statfs = (int (*)(const char *, struct statfs *))cortex_next((void *)statfs, "statfs");
    char pbuf[PATH_MAX];
    const char *target = rewrite_path(path, pbuf, sizeof(pbuf));
    return orig_statfs ? orig_statfs(target, buf) : -1;
}

int statvfs(const char *path, struct statvfs *buf) {
    static int (*orig_statvfs)(const char *, struct statvfs *) = NULL;
    if (!orig_statvfs) orig_statvfs = (int (*)(const char *, struct statvfs *))cortex_next((void *)statvfs, "statvfs");
    char pbuf[PATH_MAX];
    const char *target = rewrite_path(path, pbuf, sizeof(pbuf));
    return orig_statvfs ? orig_statvfs(target, buf) : -1;
}

// Hook chdir
int chdir(const char *path) {
    static int (*orig_chdir)(const char *) = NULL;
    if (!orig_chdir) orig_chdir = (int (*)(const char *))dlsym(RTLD_NEXT, "chdir");
    char buf[PATH_MAX];
    const char *target = rewrite_path(path, buf, sizeof(buf));
    int ret = orig_chdir ? orig_chdir(target) : -1;
    if (ret == 0) cwd_update_chdir(target);
    return ret;
}

// Hook fchdir
int fchdir(int fd) {
    static int (*orig_fchdir)(int) = NULL;
    if (!orig_fchdir) orig_fchdir = (int (*)(int))dlsym(RTLD_NEXT, "fchdir");
    int ret = orig_fchdir ? orig_fchdir(fd) : -1;
    if (ret == 0) cwd_update_fchdir(fd);
    return ret;
}

// Hook getcwd: the working directory as Ubuntu programs know it, "/tmp/x" for $CORTEX_ROOT/tmp/x
// (in either spelling of the rootfs), as readlink("/proc/self/cwd") and realpath(".") already
// answered. A program that walks the directory from "/" (rsync's receiver opens "/" and then each
// component) found "data/data/org.cortex.terminal/..." in the rootfs's "/", which does not exist
// ("change_dir#2 ... failed: No such file or directory"). A directory whose Ubuntu path would be
// taken for one of Android's (the rootfs's own /data, /proc, ...) keeps its real path, which the
// hook leaves alone.
char *getcwd(char *buf, size_t size) {
    static char *(*orig_getcwd)(char *, size_t) = NULL;
    if (!orig_getcwd) orig_getcwd = (char *(*)(char *, size_t))dlsym(RTLD_NEXT, "getcwd");
    if (!orig_getcwd) {
        errno = ENOSYS;
        return NULL;
    }
    if (buf && size == 0) {
        errno = EINVAL;
        return NULL;
    }
    // The real path in a buffer of its own: the caller's size is checked against the path it sees
    char real[PATH_MAX];
    if (!orig_getcwd(real, sizeof(real))) {
        // longer than PATH_MAX (or gone): as glibc answers
        return orig_getcwd(buf, size);
    }
    init_cortex_hook();
    const char *shown = real;
    // A program made with Bun may get the real path (see cortex_bun_real_paths())
    size_t rlen = cortex_bun_real_paths() ? 0 : rootfs_prefix_len(real);
    if (rlen > 0) {
        const char *sub = real + rlen;
        if (sub[0] == '\0') shown = "/";
        else if (!is_android_host_path(sub)) shown = sub;
    }
    size_t len = strlen(shown);
    if (!buf) {
        // glibc's extension: a buffer of `size` bytes, or of the path's length when size is 0
        size_t want = size ? size : len + 1;
        if (len + 1 > want) {
            errno = ERANGE;
            return NULL;
        }
        char *out = malloc(want);
        if (!out) {
            errno = ENOMEM;
            return NULL;
        }
        memcpy(out, shown, len + 1);
        return out;
    }
    if (len + 1 > size) {
        errno = ERANGE;
        return NULL;
    }
    memmove(buf, shown, len + 1);
    return buf;
}

char *__getcwd_chk(char *buf, size_t size, size_t buflen) {
    return getcwd(buf, size);
}

// get_current_dir_name() and getwd() look at the directory with the C library's own calls, and gave
// the real path of the rootfs ("/data/user/0/.../tmp/x" for "/tmp/x"). $PWD is taken when it is the
// directory, as glibc does (it keeps the name of a link).
char *get_current_dir_name(void) {
    const char *pwd = getenv("PWD");
    struct stat a, b;
    if (pwd && pwd[0] == '/' && stat(pwd, &a) == 0 && stat(".", &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino) {
        char *copy = strdup(pwd);
        if (copy) return copy;
    }
    return getcwd(NULL, 0);
}

static char *cortex_getwd(char *buf) {
    if (!buf) {
        errno = EINVAL;
        return NULL;
    }
    char *r = getcwd(buf, PATH_MAX);
    if (!r) snprintf(buf, PATH_MAX, "%s", strerror(errno));
    return r;
}

char *__getwd_chk(char *buf, size_t buflen) {
    return cortex_getwd(buf);
}

char *getwd(char *buf) {
    return cortex_getwd(buf);
}

// Hook realpath and canonicalize_file_name
char *realpath(const char *path, char *resolved_path) {
    static char *(*orig_realpath)(const char *, char *) = NULL;
    if (!orig_realpath) orig_realpath = (char *(*)(const char *, char *))dlsym(RTLD_NEXT, "realpath");
    if (!path) {
        errno = EINVAL;
        return NULL;
    }
    init_cortex_hook();
    if (is_proc_self_exe(path)) {
        char tmp[PATH_MAX];
        ssize_t n = handle_proc_self_exe(tmp, sizeof(tmp) - 1);
        if (n > 0) {
            tmp[n] = '\0';
            if (resolved_path) {
                strncpy(resolved_path, tmp, PATH_MAX - 1);
                resolved_path[PATH_MAX - 1] = '\0';
                return resolved_path;
            } else {
                return strdup(tmp);
            }
        }
    }
    char pbuf[PATH_MAX];
    const char *target = rewrite_path(path, pbuf, sizeof(pbuf));
    char *res = orig_realpath ? orig_realpath(target, resolved_path) : NULL;
    if (res && g_cortex_root[0] != '\0') {
        // either spelling of the rootfs: realpath() follows /data/user/0 -> /data/data where that is a link
        size_t rlen = rootfs_prefix_len(res);
        if (rlen > 0) {
            size_t rem_len = strlen(res + rlen);
            if (rem_len == 0) {
                res[0] = '/';
                res[1] = '\0';
            } else if (!is_android_host_path(res + rlen)) {
                // (a rootfs directory whose Ubuntu path would be taken for one of Android's, the
                // rootfs's own /data, /proc, ..., keeps its real path, as in getcwd())
                memmove(res, res + rlen, rem_len + 1);
            }
        }
    }
    return res;
}

char *__realpath_chk(const char *path, char *resolved_path, size_t resolved_len) {
    return realpath(path, resolved_path);
}

char *canonicalize_file_name(const char *path) {
    return realpath(path, NULL);
}

// Hook scandir and scandir64
int scandir(const char *dirp, struct dirent ***namelist,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **)) {
    static int (*orig_scandir)(const char *, struct dirent ***,
                               int (*)(const struct dirent *),
                               int (*)(const struct dirent **, const struct dirent **)) = NULL;
    if (!orig_scandir) orig_scandir = (int (*)(const char *, struct dirent ***,
                               int (*)(const struct dirent *),
                               int (*)(const struct dirent **, const struct dirent **)))cortex_next((void *)scandir, "scandir");
    char buf[PATH_MAX];
    const char *target = rewrite_path(dirp, buf, sizeof(buf));
    return orig_scandir ? orig_scandir(target, namelist, filter, compar) : -1;
}

// scandirat and pathconf: the C library's own calls into the kernel do not pass through this
// library's open/stat/unlink..., so a path of the rootfs reached the kernel as it was written
int scandirat(int dirfd, const char *dirp, struct dirent ***namelist,
              int (*filter)(const struct dirent *),
              int (*compar)(const struct dirent **, const struct dirent **)) {
    static int (*orig_scandirat)(int, const char *, struct dirent ***,
                                 int (*)(const struct dirent *),
                                 int (*)(const struct dirent **, const struct dirent **)) = NULL;
    if (!orig_scandirat) orig_scandirat = (int (*)(int, const char *, struct dirent ***,
                               int (*)(const struct dirent *),
                               int (*)(const struct dirent **, const struct dirent **)))cortex_next((void *)scandirat, "scandirat");
    char buf[PATH_MAX];
    const char *target = rewrite_path_at(dirfd, dirp, buf, sizeof(buf));
    if (!orig_scandirat) {
        errno = ENOSYS;
        return -1;
    }
    return orig_scandirat(dirfd, target, namelist, filter, compar);
}

long pathconf(const char *path, int name) {
    static long (*orig_pathconf)(const char *, int) = NULL;
    if (!orig_pathconf) orig_pathconf = (long (*)(const char *, int))cortex_next((void *)pathconf, "pathconf");
    char buf[PATH_MAX];
    const char *target = rewrite_path(path, buf, sizeof(buf));
    if (!orig_pathconf) {
        errno = ENOSYS;
        return -1;
    }
    return orig_pathconf(target, name);
}

// remove(), nftw(), ftw() and glob() of the C library call its own unlink, opendir, lstat...: not
// the ones of this library, which map the paths of the rootfs (/home, /tmp, /usr...). So they got
// those paths as they were written: remove("/tmp/x") failed with ENOENT, which made Java's
// File.delete() fail (and Gradle with it, #113), and nftw() and glob() found nothing (#114).

// remove(): unlink(), or rmdir() for a directory, as the C library does
static int cortex_remove(const char *pathname) {
    if (unlink(pathname) == 0) return 0;
    if (errno != EISDIR) return -1;
    return rmdir(pathname);
}

int remove(const char *pathname) {
    return CORTEX_KEEP_ERRNO(cortex_remove(pathname));
}

// A walk of the C library starts at the real path of the one asked for: what it gives the program's
// function has that start taken away again (the program asked for /tmp/x, and gets /tmp/x/y)
struct tree_walk {
    int (*nftw_fn)(const char *, const struct stat *, int, struct FTW *);
    int (*ftw_fn)(const char *, const struct stat *, int);
    const char *real, *virt;
    size_t real_len, virt_len;
    int chdir;
};
static __thread struct tree_walk *g_tree_walk;

// fpath with the real start replaced by the one asked for, in out; returns what the program is to see
static const char *tree_walk_path(const struct tree_walk *w, const char *fpath, char *out, size_t cap, int *shift) {
    *shift = 0;
    if (w->real_len == 0 || strncmp(fpath, w->real, w->real_len) != 0) return fpath;
    if (w->real[w->real_len - 1] != '/' && fpath[w->real_len] != '/' && fpath[w->real_len] != '\0') return fpath;
    size_t rest = strlen(fpath + w->real_len);
    if (w->virt_len + rest >= cap) return fpath;
    memcpy(out, w->virt, w->virt_len);
    memcpy(out + w->virt_len, fpath + w->real_len, rest + 1);
    *shift = (int)w->virt_len - (int)w->real_len;
    return out;
}

// What a stat() of this library would have answered about the owner
static const struct stat *tree_walk_stat(const struct stat *sb, int flag, const char *name, struct stat *copy) {
    if (!sb || flag == FTW_NS) return sb;
    *copy = *sb;
    apply_stat_emulation_for(copy, path_is_home_at(AT_FDCWD, name));
    return copy;
}

static int tree_walk_nftw_cb(const char *fpath, const struct stat *sb, int flag, struct FTW *ftwbuf) {
    struct tree_walk *w = g_tree_walk;
    char out[PATH_MAX];
    struct stat st;
    struct FTW fw = *ftwbuf;
    int shift;
    fpath = tree_walk_path(w, fpath, out, sizeof(out), &shift);
    fw.base += shift;
    sb = tree_walk_stat(sb, flag, w->chdir ? fpath + fw.base : fpath, &st);
    int r = w->nftw_fn(fpath, sb, flag, &fw);
    g_tree_walk = w; // a walk the function started has ended: this one goes on
    return r;
}

int nftw(const char *path, int (*fn)(const char *, const struct stat *, int, struct FTW *), int nopenfd, int flags) {
    static int (*orig_nftw)(const char *, int (*)(const char *, const struct stat *, int, struct FTW *), int, int) = NULL;
    if (!orig_nftw) orig_nftw = (int (*)(const char *, int (*)(const char *, const struct stat *, int, struct FTW *), int, int))cortex_next((void *)nftw, "nftw");
    if (!orig_nftw) {
        errno = ENOSYS;
        return -1;
    }
    char buf[PATH_MAX];
    const char *target = rewrite_path(path, buf, sizeof(buf));
    struct tree_walk w = {.nftw_fn = fn, .real = target == path ? NULL : target, .virt = path,
                          .real_len = target == path || !target ? 0 : strlen(target),
                          .virt_len = target == path || !target ? 0 : strlen(path),
                          .chdir = (flags & FTW_CHDIR) != 0};
    struct tree_walk *saved = g_tree_walk;
    g_tree_walk = &w;
    int r = orig_nftw(target, tree_walk_nftw_cb, nopenfd, flags);
    g_tree_walk = saved;
    return r;
}

static int tree_walk_ftw_cb(const char *fpath, const struct stat *sb, int flag) {
    struct tree_walk *w = g_tree_walk;
    char out[PATH_MAX];
    struct stat st;
    int shift;
    fpath = tree_walk_path(w, fpath, out, sizeof(out), &shift);
    sb = tree_walk_stat(sb, flag, fpath, &st);
    int r = w->ftw_fn(fpath, sb, flag);
    g_tree_walk = w;
    return r;
}

int ftw(const char *path, int (*fn)(const char *, const struct stat *, int), int nopenfd) {
    static int (*orig_ftw)(const char *, int (*)(const char *, const struct stat *, int), int) = NULL;
    if (!orig_ftw) orig_ftw = (int (*)(const char *, int (*)(const char *, const struct stat *, int), int))cortex_next((void *)ftw, "ftw");
    if (!orig_ftw) {
        errno = ENOSYS;
        return -1;
    }
    char buf[PATH_MAX];
    const char *target = rewrite_path(path, buf, sizeof(buf));
    struct tree_walk w = {.ftw_fn = fn, .real = target == path ? NULL : target, .virt = path,
                          .real_len = target == path || !target ? 0 : strlen(target),
                          .virt_len = target == path || !target ? 0 : strlen(path)};
    struct tree_walk *saved = g_tree_walk;
    g_tree_walk = &w;
    int r = orig_ftw(target, tree_walk_ftw_cb, nopenfd);
    g_tree_walk = saved;
    return r;
}

// glob(): the C library's reads the directories itself. It can be told to use other functions for
// that (GLOB_ALTDIRFUNC), and these are this library's, which map the paths. The results are the
// paths as the pattern wrote them. Not when the program chose its own functions, nor for a pattern
// relative to the working directory, which is the real one already.
int glob(const char *pattern, int flags, int (*errfunc)(const char *, int), glob_t *pglob) {
    static int (*orig_glob)(const char *, int, int (*)(const char *, int), glob_t *) = NULL;
    if (!orig_glob) orig_glob = (int (*)(const char *, int, int (*)(const char *, int), glob_t *))cortex_next((void *)glob, "glob");
    if (!orig_glob) {
        errno = ENOSYS;
        return GLOB_NOSPACE;
    }
    if (pglob && pattern && !(flags & GLOB_ALTDIRFUNC) && g_cortex_root_len > 0 && (pattern[0] == '/' || pattern[0] == '~')) {
        pglob->gl_opendir = (void *(*)(const char *))opendir;
        pglob->gl_readdir = (struct dirent *(*)(void *))readdir;
        pglob->gl_closedir = (void (*)(void *))closedir;
        pglob->gl_lstat = lstat;
        pglob->gl_stat = stat;
        flags |= GLOB_ALTDIRFUNC;
    }
    return orig_glob(pattern, flags, errfunc, pglob);
}

#if defined(__LP64__)
// Export 64-bit Large File Support (LFS) symbol aliases on 64-bit platforms so that
// calls from libraries compiled with LFS (such as libstdc++ calling fopen64) are intercepted.
__asm__(
    ".globl open64\n"        ".set open64, open\n"
    ".globl openat64\n"      ".set openat64, openat\n"
    ".globl __open64_2\n"    ".set __open64_2, __open_2\n"
    ".globl __openat64_2\n"  ".set __openat64_2, __openat_2\n"
    ".globl creat64\n"       ".set creat64, creat\n"
    ".globl fopen64\n"     ".set fopen64, fopen\n"
    ".globl freopen64\n"   ".set freopen64, freopen\n"
    ".globl stat64\n"      ".set stat64, stat\n"
    ".globl lstat64\n"     ".set lstat64, lstat\n"
    ".globl fstat64\n"     ".set fstat64, fstat\n"
    ".globl fstatat64\n"   ".set fstatat64, fstatat\n"
    ".globl truncate64\n"  ".set truncate64, truncate\n"
    ".globl statfs64\n"    ".set statfs64, statfs\n"
    ".globl statvfs64\n"   ".set statvfs64, statvfs\n"
    ".globl scandir64\n"   ".set scandir64, scandir\n"
    ".globl scandirat64\n" ".set scandirat64, scandirat\n"
    ".globl nftw64\n"      ".set nftw64, nftw\n"
    ".globl ftw64\n"       ".set ftw64, ftw\n"
    ".globl glob64\n"      ".set glob64, glob\n"
    ".globl mkstemp64\n"   ".set mkstemp64, mkstemp\n"
    ".globl mkostemp64\n"  ".set mkostemp64, mkostemp\n"
    ".globl mkstemps64\n"  ".set mkstemps64, mkstemps\n"
    ".globl mkostemps64\n" ".set mkostemps64, mkostemps\n"
    ".globl tmpfile64\n"   ".set tmpfile64, tmpfile\n"
    ".globl lseek64\n"     ".set lseek64, lseek\n"
    ".globl fseeko64\n"    ".set fseeko64, fseeko\n"
);
#endif

#endif /* !CORTEX_HOST_TEST */
