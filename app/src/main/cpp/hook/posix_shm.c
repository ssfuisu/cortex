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

// A new semaphore, initialized and mapped, from the file open on fd (written whole first); its
// mapping, or MAP_FAILED with errno
static void *sem_init_and_map(int fd, unsigned int value) {
    sem_t init;
    memset(&init, 0, sizeof(init));
    if (sem_init(&init, 1, value) != 0) return MAP_FAILED;
    if (pwrite(fd, &init, sizeof(init), 0) != (ssize_t)sizeof(init)) {
        if (errno == 0) errno = EIO;
        return MAP_FAILED;
    }
    return mmap(NULL, sizeof(sem_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
}

// A semaphore that exists: mapped from its file, once its maker has written it (one that is not made
// atomically, see below, can be seen before). NULL with errno.
static sem_t *sem_map_existing(const char *path) {
    int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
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
        return NULL;
    }
    void *p = mmap(NULL, sizeof(sem_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int e = errno;
    close(fd);
    errno = e;
    return p == MAP_FAILED ? NULL : (sem_t *)p;
}

// A new semaphore made whole under a temporary name next to `path` (the umask applies, as to
// glibc's), mapped, and only then given its name if that is free (renameat2 RENAME_NOREPLACE, else
// a hard link made by the kernel): the name never names an object that is not ready, even when its
// maker dies halfway, and what is mapped is what this call made. 1: made (*out), 0: the name was
// taken, -1: error (errno), -2: neither way to name it is available here
static int sem_make(const char *path, mode_t mode, unsigned int value, sem_t **out) {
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
    void *p = sem_init_and_map(fd, value);
    int e = errno;
    close(fd);
    if (p == MAP_FAILED) {
        syscall(SYS_unlinkat, AT_FDCWD, tmp, 0);
        errno = e;
        return -1;
    }
    int r = -2;
#ifdef SYS_renameat2
    if (syscall(SYS_renameat2, AT_FDCWD, tmp, AT_FDCWD, path, 1 /* RENAME_NOREPLACE */) == 0) {
        *out = (sem_t *)p;
        return 1;
    }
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
    if (r == 1) {
        *out = (sem_t *)p;
    } else {
        munmap(p, sizeof(sem_t));
    }
    errno = e;
    return r;
}

// The semaphores this process has open, by file: a second sem_open() of a name gets the address of
// the first, as POSIX has it and glibc does (each call mapped it anew, and a program that compares
// the two, or closes one and goes on with the other, saw two semaphores). sem_close() unmaps it
// when the last of them is closed.
#define CORTEX_SEM_OPEN_MAX 128
static struct {
    dev_t dev;
    ino_t ino;
    sem_t *sem;
    unsigned refs;
} g_open_sems[CORTEX_SEM_OPEN_MAX];
static pthread_mutex_t g_open_sems_lock = PTHREAD_MUTEX_INITIALIZER;

// The address to return for `made`, mapped from the file at `path`: one mapped before when there is
// one (`made` is unmapped), else `made`, now in the table
static sem_t *sem_opened(const char *path, sem_t *made) {
    struct stat st;
    if (stat(path, &st) != 0) return made; // removed meanwhile: not shared, as before
    pthread_mutex_lock(&g_open_sems_lock);
    int free_slot = -1;
    for (int i = 0; i < CORTEX_SEM_OPEN_MAX; i++) {
        if (g_open_sems[i].refs == 0) {
            if (free_slot < 0) free_slot = i;
            continue;
        }
        if (g_open_sems[i].dev == st.st_dev && g_open_sems[i].ino == st.st_ino) {
            g_open_sems[i].refs++;
            sem_t *old = g_open_sems[i].sem;
            pthread_mutex_unlock(&g_open_sems_lock);
            if (old != made) munmap(made, sizeof(sem_t));
            return old;
        }
    }
    if (free_slot >= 0) {
        g_open_sems[free_slot].dev = st.st_dev;
        g_open_sems[free_slot].ino = st.st_ino;
        g_open_sems[free_slot].sem = made;
        g_open_sems[free_slot].refs = 1;
    }
    pthread_mutex_unlock(&g_open_sems_lock);
    return made;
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

    for (int tries = 0; tries < 100; tries++) {
        // One that exists is opened first (no new file is needed for it)
        if (!(oflag & O_CREAT) || !(oflag & O_EXCL)) {
            sem_t *s = sem_map_existing(path);
            if (s) return sem_opened(path, s);
            if (errno != ENOENT || !(oflag & O_CREAT)) return SEM_FAILED;
        }
        sem_t *made = NULL;
        int r = sem_make(path, mode, value, &made);
        if (r == 1) return sem_opened(path, made);
        if (r == -1) return SEM_FAILED;
        if (r == 0) {
            if (oflag & O_EXCL) {
                errno = EEXIST;
                return SEM_FAILED;
            }
            continue; // made by another meanwhile: opened above
        }
        // r == -2: no way to name it atomically: made in place, mapped from its own descriptor (an
        // opener meanwhile waits for its size in sem_map_existing)
        int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
        if (fd < 0) {
            if (errno == EEXIST && !(oflag & O_EXCL)) continue;
            return SEM_FAILED;
        }
        void *p = sem_init_and_map(fd, value);
        int e = errno;
        if (p == MAP_FAILED) unlink(path); // the file this call made (only where it cannot be named atomically)
        close(fd);
        errno = e;
        return p == MAP_FAILED ? SEM_FAILED : sem_opened(path, (sem_t *)p);
    }
    errno = EAGAIN;
    return SEM_FAILED;
}

int sem_close(sem_t *sem) {
    if (!sem || sem == SEM_FAILED) {
        errno = EINVAL;
        return -1;
    }
    pthread_mutex_lock(&g_open_sems_lock);
    for (int i = 0; i < CORTEX_SEM_OPEN_MAX; i++) {
        if (g_open_sems[i].refs > 0 && g_open_sems[i].sem == sem) {
            if (--g_open_sems[i].refs > 0) {
                pthread_mutex_unlock(&g_open_sems_lock);
                return 0; // still open by another sem_open() of the name
            }
            g_open_sems[i].sem = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&g_open_sems_lock);
    return munmap(sem, sizeof(sem_t));
}

int sem_unlink(const char *name) {
    char path[PATH_MAX];
    if (posix_shm_path(name, "sem.", path, sizeof(path)) != 0) return -1;
    return unlink(path);
}

#endif /* !CORTEX_HOST_TEST */
