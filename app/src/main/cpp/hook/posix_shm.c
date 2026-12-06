// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// POSIX shared memory and named semaphores: shm_open(), sem_open() and their kin. glibc keeps them
// as files in /dev/shm, which it opens from inside itself, where the hook does not reach, and
// Android has no /dev/shm: every one of them failed with ENOENT. Python's multiprocessing (Lock,
// Queue, Pool, ProcessPoolExecutor) failed at its first lock. They are files of the rootfs's
// /dev/shm (its tmp/shm) here, named as glibc names them ("sem." before a semaphore's name), so
// programs that look there find them.

#ifndef CORTEX_HOST_TEST

#include <semaphore.h>

// The file of the object `name` ("/x" or "x") with `prefix` before it, into out. 0, or -1 with
// errno as glibc's: EINVAL for an empty name or one with a '/' past its start, ENAMETOOLONG.
static int posix_shm_path(const char *name, const char *prefix, char *out, size_t outsz) {
    if (!name) {
        errno = EINVAL;
        return -1;
    }
    while (*name == '/') name++;
    size_t len = strlen(name);
    size_t plen = strlen(prefix);
    if (len == 0 || strchr(name, '/') != NULL) {
        errno = EINVAL;
        return -1;
    }
    if (len + plen > NAME_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    init_cortex_hook();
    if (g_cortex_root[0] == '\0') {
        errno = ENOSYS;
        return -1;
    }
    char dir[PATH_MAX];
    if ((size_t)snprintf(dir, sizeof(dir), "%s/tmp/shm", g_cortex_root) >= sizeof(dir)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    // made on first use, open to everybody as /dev/shm is (a missing or root-only tmp/shm of an
    // older rootfs is mended)
    struct stat st;
    if (stat(dir, &st) != 0) {
        int saved = errno;
        if (mkdir(dir, 01777) != 0 && errno != EEXIST) {
            errno = saved;
            return -1;
        }
        chmod(dir, 01777);
    } else if ((st.st_mode & 07777) != 01777) {
        chmod(dir, 01777);
    }
    if ((size_t)snprintf(out, outsz, "%s/%s%s", dir, prefix, name) >= outsz) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

int shm_open(const char *name, int oflag, mode_t mode) {
    char path[PATH_MAX];
    if (posix_shm_path(name, "", path, sizeof(path)) != 0) return -1;
    return open(path, oflag | O_NOFOLLOW | O_CLOEXEC, mode);
}

int shm_unlink(const char *name) {
    char path[PATH_MAX];
    if (posix_shm_path(name, "", path, sizeof(path)) != 0) return -1;
    return unlink(path);
}

// An initialized semaphore made under a temporary name next to `path`, then given its name only if
// that is free (renameat2 RENAME_NOREPLACE, else a hard link made by the kernel): the name never
// names an object that is not ready, even when its maker dies halfway. 1: made, 0: the name was
// taken, -1: error (errno), -2: neither way is available here
static int sem_publish(const char *path, mode_t mode, unsigned int value) {
    char tmp[PATH_MAX];
    const char *slash = strrchr(path, '/');
    if (!slash) {
        errno = EINVAL;
        return -1;
    }
    int fd = -1;
    for (int tries = 0; tries < 100 && fd < 0; tries++) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if ((size_t)snprintf(tmp, sizeof(tmp), "%.*s/.sem-%d-%lx-%d", (int)(slash - path), path, (int)getpid(),
                             (unsigned long)ts.tv_nsec, tries) >= sizeof(tmp)) {
            errno = ENAMETOOLONG;
            return -1;
        }
        fd = open(tmp, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
        if (fd < 0 && errno != EEXIST) return -1;
    }
    if (fd < 0) return -1;
    fchmod(fd, mode & 07777); // the umask does not apply, as glibc does
    sem_t init;
    memset(&init, 0, sizeof(init));
    int ok = sem_init(&init, 1, value) == 0 && pwrite(fd, &init, sizeof(init), 0) == (ssize_t)sizeof(init);
    int e = errno;
    close(fd);
    if (!ok) {
        unlink(tmp);
        errno = e ? e : EIO;
        return -1;
    }
    int r = -2;
#ifdef SYS_renameat2
    if (syscall(SYS_renameat2, AT_FDCWD, tmp, AT_FDCWD, path, 1 /* RENAME_NOREPLACE */) == 0) return 1;
    if (errno == EEXIST) r = 0;
    else if (errno != ENOSYS && errno != EINVAL && errno != EPERM && errno != EOPNOTSUPP) r = -1;
#endif
    if (r == -2) {
        // the kernel's link (the hook's falls back to a copy, which is visible while it is made)
        if (syscall(SYS_linkat, AT_FDCWD, tmp, AT_FDCWD, path, 0) == 0) r = 1;
        else if (errno == EEXIST) r = 0;
        else if (errno != EPERM && errno != EACCES && errno != EXDEV && errno != ENOSYS && errno != EOPNOTSUPP) r = -1;
    }
    e = errno;
    syscall(SYS_unlinkat, AT_FDCWD, tmp, 0);
    errno = e;
    return r;
}

sem_t *sem_open(const char *name, int oflag, ...) {
    mode_t mode = 0;
    unsigned int value = 0;
    if (oflag & O_CREAT) {
        va_list ap;
        va_start(ap, oflag);
        mode = (mode_t)va_arg(ap, int);
        value = va_arg(ap, unsigned int);
        va_end(ap);
        if (value > (unsigned int)SEM_VALUE_MAX) {
            errno = EINVAL;
            return SEM_FAILED;
        }
    }
    char path[PATH_MAX];
    if (posix_shm_path(name, "sem.", path, sizeof(path)) != 0) return SEM_FAILED;

    int fd = -1, created = 0;
    for (int tries = 0; tries < 100; tries++) {
        if (oflag & O_CREAT) {
            int p = sem_publish(path, mode, value);
            if (p == 1) created = 1;
            else if (p == 0 && (oflag & O_EXCL)) {
                errno = EEXIST;
                return SEM_FAILED;
            } else if (p == -1) {
                return SEM_FAILED;
            } else if (p == -2) {
                // no way to publish it whole: made in place, and an opener waits for its size below
                fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
                if (fd >= 0) {
                    sem_t init;
                    memset(&init, 0, sizeof(init));
                    if (sem_init(&init, 1, value) != 0 || pwrite(fd, &init, sizeof(init), 0) != (ssize_t)sizeof(init)) {
                        int e = errno;
                        unlink(path);
                        close(fd);
                        errno = e ? e : EIO;
                        return SEM_FAILED;
                    }
                    created = 1;
                    break;
                }
                if (errno != EEXIST || (oflag & O_EXCL)) return SEM_FAILED;
            }
        }
        fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) break;
        // removed between the two steps: made again
        if (errno != ENOENT || !(oflag & O_CREAT)) return SEM_FAILED;
    }
    if (fd < 0) return SEM_FAILED;

    if (!created) {
        struct stat st;
        int waited = 0;
        while (fstat(fd, &st) == 0 && st.st_size < (off_t)sizeof(sem_t) && waited < 2000) {
            struct timespec ts = { 0, 1000000 };
            nanosleep(&ts, NULL);
            waited++;
        }
        if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(sem_t)) {
            close(fd);
            errno = EINVAL;
            return SEM_FAILED;
        }
    }
    void *p = mmap(NULL, sizeof(sem_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int e = errno;
    close(fd);
    if (p == MAP_FAILED) {
        if (created) unlink(path); // the name is free again for a retry
        errno = e;
        return SEM_FAILED;
    }
    return (sem_t *)p;
}

int sem_close(sem_t *sem) {
    if (!sem || sem == SEM_FAILED) {
        errno = EINVAL;
        return -1;
    }
    return munmap(sem, sizeof(sem_t));
}

int sem_unlink(const char *name) {
    char path[PATH_MAX];
    if (posix_shm_path(name, "sem.", path, sizeof(path)) != 0) return -1;
    return unlink(path);
}

#endif /* !CORTEX_HOST_TEST */
