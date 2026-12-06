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
    snprintf(dir, sizeof(dir), "%s/tmp/shm", g_cortex_root);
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
            fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
            if (fd >= 0) {
                created = 1;
                break;
            }
            if (errno != EEXIST || (oflag & O_EXCL)) return SEM_FAILED;
        }
        fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) break;
        // removed between the two opens: made again
        if (errno != ENOENT || !(oflag & O_CREAT)) return SEM_FAILED;
    }
    if (fd < 0) return SEM_FAILED;

    if (created) {
        // the whole semaphore in one write: who opens it meanwhile waits for its size below
        sem_t init;
        memset(&init, 0, sizeof(init));
        if (sem_init(&init, 1, value) != 0 || pwrite(fd, &init, sizeof(init), 0) != (ssize_t)sizeof(init)) {
            int e = errno;
            unlink(path);
            close(fd);
            errno = e ? e : EIO;
            return SEM_FAILED;
        }
    } else {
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
