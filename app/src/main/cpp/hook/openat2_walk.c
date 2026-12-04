// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// openat2() with RESOLVE_* flags where the kernel has no openat2 (Linux before 5.6, the kernel of
// many phones) or Android's seccomp filter refuses it: the path is walked one component at a
// time with openat(O_PATH | O_NOFOLLOW), so that RESOLVE_BENEATH, RESOLVE_IN_ROOT and
// RESOLVE_NO_SYMLINKS hold for every component, as the kernel's would. GNU tar 1.35 extracts every
// file through openat2(RESOLVE_BENEATH) and has no fallback of its own (#84). Also built by
// tests/native (no hooks used: only relative openat() calls, which the hook passes on unchanged).

#define CORTEX_RESOLVE_NO_XDEV 0x01
#define CORTEX_RESOLVE_NO_MAGICLINKS 0x02
#define CORTEX_RESOLVE_NO_SYMLINKS 0x04
#define CORTEX_RESOLVE_BENEATH 0x08
#define CORTEX_RESOLVE_IN_ROOT 0x10
#define CORTEX_RESOLVE_CACHED 0x20
#define CORTEX_RESOLVE_ALL 0x3f
#define CORTEX_WALK_FDS_INLINE 64
#define CORTEX_WALK_MAX_LINKS 40

static int openat2_walk_grow(int **fds, int *fds_inline, size_t *cap) {
    size_t ncap = *cap * 2;
    int *n = *fds == fds_inline ? malloc(ncap * sizeof(int)) : realloc(*fds, ncap * sizeof(int));
    if (!n) return 0;
    if (*fds == fds_inline) memcpy(n, fds_inline, *cap * sizeof(int));
    *fds = n;
    *cap = ncap;
    return 1;
}

static void openat2_walk_close(int *fds, int depth) {
    for (int i = depth; i >= 0; i--) {
        if (fds[i] >= 0) close(fds[i]);
    }
}

// Returns the new descriptor, or -1 with errno set as the kernel's openat2() would set it.
static int cortex_openat2_walk(int dirfd, const char *path, int flags, mode_t mode, uint64_t resolve) {
    if (!path) {
        errno = EFAULT;
        return -1;
    }
    // RESOLVE_NO_XDEV and RESOLVE_NO_MAGICLINKS cannot be checked from user space (mounts that share
    // a device, procfs links): such a request gets ENOSYS, as before the walk existed
    if (resolve & (CORTEX_RESOLVE_NO_XDEV | CORTEX_RESOLVE_NO_MAGICLINKS)) {
        errno = ENOSYS;
        return -1;
    }
    if ((resolve & ~(uint64_t)CORTEX_RESOLVE_ALL) != 0 ||
        ((resolve & CORTEX_RESOLVE_BENEATH) && (resolve & CORTEX_RESOLVE_IN_ROOT))) {
        errno = EINVAL;
        return -1;
    }
    if (resolve & CORTEX_RESOLVE_CACHED) {
        // "only from the cache": the kernel answers EAGAIN when it would have to block, callers retry
        // without the flag
        errno = EAGAIN;
        return -1;
    }
    if (path[0] == '\0') {
        errno = ENOENT;
        return -1;
    }
    const int scoped = (resolve & (CORTEX_RESOLVE_BENEATH | CORTEX_RESOLVE_IN_ROOT)) != 0;

    // The rest of the path still to walk, in one of two buffers (a symlink's target is put in front
    // of what is left of the path, in the other buffer)
    static __thread char bufs[2][PATH_MAX];
    int cur_buf = 0;
    size_t plen = strlen(path);
    if (plen >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(bufs[0], path, plen + 1);
    char *p = bufs[0];

    // One descriptor per directory walked into (".." goes back to the one before, never above the
    // start); on the stack up to 64 levels, on the heap beyond
    int fds_inline[CORTEX_WALK_FDS_INLINE];
    int *fds = fds_inline;
    size_t fds_cap = CORTEX_WALK_FDS_INLINE;
    int depth = 0;
    if (p[0] == '/') {
        if (resolve & CORTEX_RESOLVE_BENEATH) {
            errno = EXDEV;
            return -1;
        }
        // RESOLVE_IN_ROOT: "/" is dirfd itself; otherwise the real "/"
        fds[0] = (resolve & CORTEX_RESOLVE_IN_ROOT)
            ? (dirfd == AT_FDCWD ? openat(AT_FDCWD, ".", O_PATH | O_DIRECTORY | O_CLOEXEC) : fcntl(dirfd, F_DUPFD_CLOEXEC, 0))
            : (int)syscall(SYS_openat, (long)AT_FDCWD, (long)"/", (long)(O_PATH | O_DIRECTORY | O_CLOEXEC), 0L, 0L, 0L);
    } else {
        fds[0] = dirfd == AT_FDCWD ? openat(AT_FDCWD, ".", O_PATH | O_DIRECTORY | O_CLOEXEC) : fcntl(dirfd, F_DUPFD_CLOEXEC, 0);
    }
    if (fds[0] < 0) return -1;
    const int root_fd_is_scope = scoped;

    int links = 0;
    int result = -1;
    int err = 0;
    for (;;) {
        while (*p == '/') p++;
        if (*p == '\0') {
            // the path ended in a directory ("dir/", ".", "..")
            result = openat(fds[depth], ".", flags, mode);
            if (result < 0) err = errno;
            break;
        }
        char *end = strchr(p, '/');
        size_t clen = end ? (size_t)(end - p) : strlen(p);
        char comp[NAME_MAX + 1];
        if (clen > NAME_MAX) {
            err = ENAMETOOLONG;
            break;
        }
        memcpy(comp, p, clen);
        comp[clen] = '\0';
        char *rest = end ? end : p + clen; // starts with '/' or is ""
        const int trailing_slash = end != NULL;
        const char *after = rest;
        while (*after == '/') after++;
        const int is_last = *after == '\0';

        if (strcmp(comp, ".") == 0) {
            p = rest;
            continue;
        }
        if (strcmp(comp, "..") == 0) {
            if (depth > 0) {
                close(fds[depth]);
                depth--;
            } else if (resolve & CORTEX_RESOLVE_BENEATH) {
                err = EXDEV;
                break;
            } else if (!(resolve & CORTEX_RESOLVE_IN_ROOT)) {
                // not scoped: the real parent of the starting directory
                int up = openat(fds[0], "..", O_PATH | O_DIRECTORY | O_CLOEXEC);
                if (up < 0) {
                    err = errno;
                    break;
                }
                close(fds[0]);
                fds[0] = up;
            }
            // RESOLVE_IN_ROOT: ".." of the root is the root
            p = rest;
            continue;
        }

        int fd = openat(fds[depth], comp, O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            if (is_last && !trailing_slash && errno == ENOENT && (flags & O_CREAT)) {
                result = openat(fds[depth], comp, flags | O_NOFOLLOW, mode);
                if (result < 0) err = errno;
            } else if (is_last && trailing_slash && errno == ENOENT && (flags & O_CREAT)) {
                err = EISDIR; // "name/" cannot be created as a file
            } else {
                err = errno;
            }
            break;
        }
        struct stat st;
        if (fstat(fd, &st) != 0) {
            err = errno;
            close(fd);
            break;
        }
        if (S_ISLNK(st.st_mode)) {
            if (is_last && !trailing_slash && (flags & O_NOFOLLOW)) {
                // the link itself (O_PATH) or ELOOP, as the kernel decides
                close(fd);
                result = openat(fds[depth], comp, flags, mode);
                if (result < 0) err = errno;
                break;
            }
            if (is_last && (flags & O_CREAT) && (flags & O_EXCL)) {
                // O_CREAT | O_EXCL never follows the last name: a symlink there, dangling or not, exists
                close(fd);
                err = EEXIST;
                break;
            }
            if ((resolve & CORTEX_RESOLVE_NO_SYMLINKS) || ++links > CORTEX_WALK_MAX_LINKS) {
                close(fd);
                err = ELOOP;
                break;
            }
            char target[PATH_MAX];
            ssize_t tlen = readlinkat(fds[depth], comp, target, sizeof(target) - 1);
            close(fd);
            if (tlen <= 0) {
                err = tlen == 0 ? ENOENT : errno;
                break;
            }
            target[tlen] = '\0';
            if (target[0] == '/') {
                if (resolve & CORTEX_RESOLVE_BENEATH) {
                    err = EXDEV;
                    break;
                }
                // back to the root: dirfd's for RESOLVE_IN_ROOT, else the real "/"
                if (!root_fd_is_scope) {
                    int r = (int)syscall(SYS_openat, (long)AT_FDCWD, (long)"/", (long)(O_PATH | O_DIRECTORY | O_CLOEXEC), 0L, 0L, 0L);
                    if (r < 0) {
                        err = errno;
                        break;
                    }
                    openat2_walk_close(fds, depth);
                    fds[0] = r;
                    depth = 0;
                } else {
                    while (depth > 0) close(fds[depth--]);
                }
            }
            // target + rest, in the other buffer
            size_t rlen = strlen(rest);
            if ((size_t)tlen + rlen >= PATH_MAX) {
                err = ENAMETOOLONG;
                break;
            }
            char *nb = bufs[cur_buf ^ 1];
            memcpy(nb, target, (size_t)tlen);
            memcpy(nb + tlen, rest, rlen + 1);
            cur_buf ^= 1;
            p = nb;
            continue;
        }
        if (is_last && !trailing_slash) {
            close(fd);
            result = openat(fds[depth], comp, flags | O_NOFOLLOW, mode);
            if (result < 0) {
                err = errno;
            } else if (!(flags & O_NOFOLLOW)) {
                // replaced by a symlink since it was looked at: O_PATH opened the link itself, which
                // the caller did not ask for (the kernel would have followed it, or refused it)
                struct stat st2;
                if (fstat(result, &st2) == 0 && S_ISLNK(st2.st_mode)) {
                    close(result);
                    result = -1;
                    err = ELOOP;
                }
            }
            break;
        }
        if (!S_ISDIR(st.st_mode)) {
            close(fd);
            err = ENOTDIR;
            break;
        }
        if ((size_t)depth + 1 >= fds_cap && !openat2_walk_grow(&fds, fds_inline, &fds_cap)) {
            close(fd);
            err = ENOMEM;
            break;
        }
        fds[++depth] = fd;
        p = rest;
    }
    openat2_walk_close(fds, depth);
    if (fds != fds_inline) free(fds);
    if (result < 0) errno = err ? err : EIO;
    return result;
}
