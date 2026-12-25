#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <pwd.h>
#include <grp.h>
#include <assert.h>

#define CORTEX_HOST_TEST 1
#include "../../app/src/main/cpp/cortex-pty.c"
#include "../../app/src/main/cpp/cortex-hook.c"

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define ASSERT_TRUE(cond, msg) do { \
    g_tests_run++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s (%s)\n", __func__, __LINE__, msg, #cond); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define ASSERT_EQ(actual, expected, msg) do { \
    g_tests_run++; \
    long long _a = (long long)(actual); \
    long long _e = (long long)(expected); \
    if (_a != _e) { \
        fprintf(stderr, "FAIL [%s:%d]: %s (expected %lld, got %lld)\n", __func__, __LINE__, msg, _e, _a); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define ASSERT_STR_EQ(actual, expected, msg) do { \
    g_tests_run++; \
    const char *_a = (actual); \
    const char *_e = (expected); \
    if (!_a || !_e || strcmp(_a, _e) != 0) { \
        fprintf(stderr, "FAIL [%s:%d]: %s (expected '%s', got '%s')\n", __func__, __LINE__, msg, _e ? _e : "NULL", _a ? _a : "NULL"); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

/* Helper: locate writable temporary directory across host Linux, CI, and Android/Termux */
static const char *get_test_tmp_dir(void) {
    const char *tmp = getenv("TMPDIR");
    if (tmp && tmp[0] != '\0' && access(tmp, W_OK) == 0) return tmp;
    if (access("/tmp", W_OK) == 0) return "/tmp";
    return ".";
}

/* Helper: recursively remove a temporary directory */
static void rm_rf(const char *path) {
    if (!path || path[0] == '\0' || strcmp(path, "/") == 0) return;
    char cmd[PATH_MAX + 32];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
    int r = system(cmd);
    (void)r;
}

/* Helper: populate a 512-byte POSIX ustar header with valid checksum */
static void init_tar_header(char block[512], const char *name, const char *prefix,
                            unsigned long mode, unsigned long long size,
                            char typeflag, const char *linkname) {
    memset(block, 0, 512);
    if (name) {
        strncpy(block, name, 100);
    }
    snprintf(block + 100, 8, "%07lo", mode & 07777UL);
    snprintf(block + 108, 8, "%07o", 0);
    snprintf(block + 116, 8, "%07o", 0);
    snprintf(block + 124, 12, "%011llo", size);
    snprintf(block + 136, 12, "%011o", 1700000000);
    memset(block + 148, ' ', 8);
    block[156] = typeflag;
    if (linkname) {
        strncpy(block + 157, linkname, 100);
    }
    memcpy(block + 257, "ustar", 5);
    block[262] = '\0';
    memcpy(block + 263, "00", 2);
    if (prefix) {
        strncpy(block + 345, prefix, 155);
    }
    unsigned long chksum = 0;
    for (int i = 0; i < 512; i++) {
        chksum += (unsigned char)block[i];
    }
    snprintf(block + 148, 7, "%06lo", chksum);
    block[154] = '\0';
    block[155] = ' ';
}

static void write_padded_data(int fd, const void *data, size_t len) {
    if (len == 0) return;
    ssize_t w = write(fd, data, len);
    (void)w;
    size_t rem = len % 512;
    if (rem != 0) {
        char pad[512];
        memset(pad, 0, sizeof(pad));
        w = write(fd, pad, 512 - rem);
        (void)w;
    }
}

static void write_eof_blocks(int fd) {
    char zero[1024];
    memset(zero, 0, sizeof(zero));
    ssize_t w = write(fd, zero, sizeof(zero));
    (void)w;
}

/* 1. Test has_dotdot_component & strip_tar_prefix */
static void test_tar_path_helpers(void) {
    ASSERT_EQ(has_dotdot_component(".."), 1, "bare '..' must be rejected");
    ASSERT_EQ(has_dotdot_component("../a"), 1, "leading '../a' must be rejected");
    ASSERT_EQ(has_dotdot_component("a/../b"), 1, "middle 'a/../b' must be rejected");
    ASSERT_EQ(has_dotdot_component("a/.."), 1, "trailing 'a/..' must be rejected");
    ASSERT_EQ(has_dotdot_component("a/.../b"), 0, "triple dot 'a/.../b' must be allowed");
    ASSERT_EQ(has_dotdot_component("foo..bar"), 0, "'foo..bar' must be allowed");
    ASSERT_EQ(has_dotdot_component(".bashrc"), 0, "'.bashrc' must be allowed");

    ASSERT_STR_EQ(strip_tar_prefix("./.bashrc"), ".bashrc", "leading './' stripped, dotfile '.bashrc' preserved");
    ASSERT_STR_EQ(strip_tar_prefix(".bashrc"), ".bashrc", "dotfile '.bashrc' preserved directly");
    ASSERT_STR_EQ(strip_tar_prefix("./.profile"), ".profile", "dotfile '.profile' preserved");
    ASSERT_STR_EQ(strip_tar_prefix("./root/.bashrc"), "root/.bashrc", "nested dotfile preserved");
    ASSERT_STR_EQ(strip_tar_prefix("///./usr/bin/env"), "usr/bin/env", "leading slashes and ./ stripped");
    ASSERT_STR_EQ(strip_tar_prefix("./"), "", "root directory entry './' becomes empty");
    ASSERT_STR_EQ(strip_tar_prefix("."), "", "root directory entry '.' becomes empty");
}

/* 2. Test symlink target containment */
static void test_symlink_containment(void) {
    ASSERT_EQ(is_symlink_target_safe("etc/alternatives/awk", "../../usr/bin/mawk"), 1,
              "relative symlink staying within root must be allowed");
    ASSERT_EQ(is_symlink_target_safe("usr/bin/awk", "../../etc/alternatives/awk"), 1,
              "usr/bin/awk -> ../../etc/alternatives/awk must be allowed");
    ASSERT_EQ(is_symlink_target_safe("etc/alternatives/awk", "../../../etc/passwd"), 0,
              "relative symlink escaping root must be rejected");
    ASSERT_EQ(is_symlink_target_safe("top_link", "../outside"), 0,
              "top-level symlink escaping root must be rejected");
    ASSERT_EQ(is_symlink_target_safe("foo/", "../x"), 0,
              "a link named with a slash at its end is at the top: its ../ leaves the directory");
    ASSERT_EQ(is_symlink_target_safe("a/foo//", "../x"), 1,
              "slashes at the end of a deeper link's name do not change its directory");
    ASSERT_EQ(is_symlink_target_safe("etc/alternatives/awk", "/etc/passwd"), 0,
              "absolute symlink target must be rejected");
}

/* 3. Test PAX extended header ('x') parsing for path= and linkpath= > 100 chars */
static void test_pax_header_parsing(void) {
    char long_p[256];
    memset(long_p, 'a', 140);
    long_p[140] = '\0';
    memcpy(long_p, "usr/share/doc/", 14);

    char long_l[256];
    memset(long_l, 'b', 130);
    long_l[130] = '\0';
    memcpy(long_l, "../lib/", 7);

    char pax_data[1024];
    char rec1[512], rec2[512];
    /* Format PAX record: "<len> key=value\n" */
    int body1_len = snprintf(NULL, 0, " path=%s\n", long_p);
    int total1 = body1_len + 3; /* 3 digits for length */
    snprintf(rec1, sizeof(rec1), "%d path=%s\n", total1, long_p);

    int body2_len = snprintf(NULL, 0, " linkpath=%s\n", long_l);
    int total2 = body2_len + 3;
    snprintf(rec2, sizeof(rec2), "%d linkpath=%s\n", total2, long_l);

    int offset = snprintf(pax_data, sizeof(pax_data), "%s%s11 size=42\n", rec1, rec2);

    char parsed_path[PATH_MAX] = {0};
    char parsed_link[PATH_MAX] = {0};
    unsigned long long parsed_size = 0;
    int has_size = 0;

    int rc = parse_pax_headers(pax_data, (size_t)offset,
                               parsed_path, sizeof(parsed_path),
                               parsed_link, sizeof(parsed_link),
                               &parsed_size, &has_size);
    ASSERT_EQ(rc, 0, "valid PAX header must parse cleanly");
    ASSERT_STR_EQ(parsed_path, long_p, "PAX path > 100 chars must match");
    ASSERT_STR_EQ(parsed_link, long_l, "PAX linkpath > 100 chars must match");
    ASSERT_EQ(has_size, 1, "PAX size must be flagged present");
    ASSERT_EQ(parsed_size, 42ULL, "PAX size must equal 42");

    /* Oversized path >= PATH_MAX must be rejected */
    size_t huge_len = PATH_MAX + 64;
    char *huge_pax = malloc(huge_len + 64);
    ASSERT_TRUE(huge_pax != NULL, "alloc huge_pax");
    char *huge_val = malloc(huge_len + 1);
    ASSERT_TRUE(huge_val != NULL, "alloc huge_val");
    memset(huge_val, 'x', huge_len);
    huge_val[huge_len] = '\0';
    int body_huge = (int)huge_len + 7; /* " path=\n" */
    int digits = snprintf(NULL, 0, "%d", body_huge + 4);
    int total_huge = body_huge + digits;
    int written = snprintf(huge_pax, huge_len + 64, "%d path=%s\n", total_huge, huge_val);
    int rc_huge = parse_pax_headers(huge_pax, (size_t)written,
                                    parsed_path, sizeof(parsed_path),
                                    parsed_link, sizeof(parsed_link),
                                    &parsed_size, &has_size);
    free(huge_val);
    free(huge_pax);
    ASSERT_EQ(rc_huge, -1, "oversized PAX path >= PATH_MAX must be rejected");
}

/* 4. End-to-end extract_tar_archive tests */
// Runs a shell command made like printf's text; 0 when it succeeded
__attribute__((format(printf, 1, 2)))
static int sh(const char *fmt, ...) {
    char cmd[3 * PATH_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    return system(cmd) == 0 ? 0 : -1;
}

/* 4z. The bootstrap archive is a .tar.zst: the extractor decompresses it, from a file or a pipe */
static void test_extract_zstd_tar(void) {
    if (system("command -v zstd >/dev/null 2>&1") != 0) {
        // GitHub's runners have it; elsewhere the test is left out
        ASSERT_TRUE(getenv("CI") == NULL, "zstd is installed in CI");
        fprintf(stderr, "SKIP the zstd tests: no zstd\n");
        return;
    }
    char base[PATH_MAX], src[PATH_MAX], tar[PATH_MAX], zst[PATH_MAX], dest[PATH_MAX], path[PATH_MAX];
    snprintf(base, sizeof(base), "%s/cortex_zstd_test_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(base) != NULL, "mkdtemp");
    snprintf(src, sizeof(src), "%s/src", base);
    snprintf(tar, sizeof(tar), "%s/bootstrap.tar", base);
    snprintf(zst, sizeof(zst), "%s/bootstrap.tar.zst", base);
    // Files larger than zstd's buffers, a link and an empty directory
    ASSERT_EQ(sh("mkdir -p '%s/usr/bin' '%s/usr/lib/empty'", src, src), 0, "source tree");
    ASSERT_EQ(sh("head -c 3000000 /dev/urandom > '%s/usr/lib/random.bin' && seq 1 400000 > '%s/usr/lib/numbers.txt'", src, src), 0, "big files");
    ASSERT_EQ(sh("echo hello > '%s/usr/bin/hello' && ln -s hello '%s/usr/bin/hi'", src, src), 0, "small file and a link");
    ASSERT_EQ(sh("tar -C '%s' -cf '%s' usr", src, tar), 0, "tar");
    ASSERT_EQ(sh("zstd -q -19 '%s' -o '%s'", tar, zst), 0, "zstd -19");

    snprintf(dest, sizeof(dest), "%s/dest-file", base);
    mkdir(dest, 0755);
    ASSERT_EQ(extract_tar_archive(zst, dest), 0, "a .tar.zst file extracts");
    ASSERT_EQ(sh("diff -r '%s' '%s'", src, dest), 0, "with the same files");
    snprintf(path, sizeof(path), "%s/usr/bin/hi", dest);
    char link[16] = "";
    ASSERT_TRUE(readlink(path, link, sizeof(link) - 1) == 5 && strcmp(link, "hello") == 0, "and the link");

    // Through a pipe, as the app gives it (another process writes the asset into it)
    int fds[2];
    ASSERT_EQ(pipe(fds), 0, "pipe");
    pid_t writer = fork();
    if (writer == 0) {
        close(fds[0]);
        int in = open(zst, O_RDONLY);
        char buf[7777];
        ssize_t n;
        while (in >= 0 && (n = read(in, buf, sizeof(buf))) > 0) {
            if (write(fds[1], buf, (size_t)n) != n) break;
        }
        _exit(0);
    }
    close(fds[1]);
    snprintf(dest, sizeof(dest), "%s/dest-pipe", base);
    mkdir(dest, 0755);
    ASSERT_EQ(extract_tar_fd(fds[0], dest), 0, "a .tar.zst from a pipe extracts");
    close(fds[0]);
    waitpid(writer, NULL, 0);
    ASSERT_EQ(sh("diff -r '%s' '%s'", src, dest), 0, "with the same files");

    // Two frames one after the other (zstd writes them so for input it gets in parts)
    char two[PATH_MAX];
    snprintf(two, sizeof(two), "%s/two.tar.zst", base);
    ASSERT_EQ(sh("head -c 1048576 '%s' | zstd -q -3 > '%s'", tar, two), 0, "first frame");
    ASSERT_EQ(sh("tail -c +1048577 '%s' | zstd -q -3 >> '%s'", tar, two), 0, "second frame");
    snprintf(dest, sizeof(dest), "%s/dest-two", base);
    mkdir(dest, 0755);
    ASSERT_EQ(extract_tar_archive(two, dest), 0, "two frames extract");
    ASSERT_EQ(sh("diff -r '%s' '%s'", src, dest), 0, "with the same files");

    // A download that broke off, and damaged data
    char cut[PATH_MAX], bad[PATH_MAX];
    snprintf(cut, sizeof(cut), "%s/cut.tar.zst", base);
    snprintf(bad, sizeof(bad), "%s/bad.tar.zst", base);
    ASSERT_EQ(sh("head -c 400000 '%s' > '%s'", zst, cut), 0, "cut archive");
    snprintf(dest, sizeof(dest), "%s/dest-cut", base);
    mkdir(dest, 0755);
    ASSERT_EQ(extract_tar_archive(cut, dest), -1, "an archive that ends too early fails");
    ASSERT_EQ(sh("cp '%s' '%s'", zst, bad), 0, "a copy");
    ASSERT_EQ(sh("dd if=/dev/zero of='%s' bs=1 seek=200000 count=4096 conv=notrunc 2>/dev/null", bad), 0, "damaged in the middle");
    snprintf(dest, sizeof(dest), "%s/dest-bad", base);
    mkdir(dest, 0755);
    ASSERT_EQ(extract_tar_archive(bad, dest), -1, "a damaged archive fails");

    // Data that does not compress is stored as it is, which only the frame's checksum at the end
    // covers: random data, damaged in its middle. The extractor stops at the archive's end marker;
    // a megabyte that does not compress after it keeps the checksum out of what it has read then
    char blob_src[PATH_MAX], blob_tar[PATH_MAX], blob_zst[PATH_MAX];
    snprintf(blob_src, sizeof(blob_src), "%s/blob", base);
    snprintf(blob_tar, sizeof(blob_tar), "%s/blob.tar", base);
    snprintf(blob_zst, sizeof(blob_zst), "%s/blob.tar.zst", base);
    ASSERT_EQ(sh("mkdir -p '%s/data' && head -c 2000000 /dev/urandom > '%s/data/random.bin'", blob_src, blob_src), 0, "random data");
    ASSERT_EQ(sh("tar -C '%s' -cf '%s' data && head -c 1000000 /dev/urandom >> '%s'", blob_src, blob_tar, blob_tar), 0, "its archive");
    ASSERT_EQ(sh("zstd -q -19 '%s' -o '%s'", blob_tar, blob_zst), 0, "compressed");
    snprintf(dest, sizeof(dest), "%s/dest-blob", base);
    mkdir(dest, 0755);
    ASSERT_EQ(extract_tar_archive(blob_zst, dest), 0, "random data extracts");
    ASSERT_EQ(sh("dd if=/dev/zero of='%s' bs=1 seek=1000000 count=64 conv=notrunc 2>/dev/null", blob_zst), 0, "damaged inside the stored data");
    snprintf(dest, sizeof(dest), "%s/dest-blob-bad", base);
    mkdir(dest, 0755);
    ASSERT_EQ(extract_tar_archive(blob_zst, dest), -1, "damage that only the checksum shows fails");

    // The extractor stops at an entry it refuses while the decoder thread still has megabytes for
    // it (more than the pipe holds): it fails, and does not wait for the decoder forever
    char stop_src[PATH_MAX], stop_zst[PATH_MAX];
    snprintf(stop_src, sizeof(stop_src), "%s/stop", base);
    snprintf(stop_zst, sizeof(stop_zst), "%s/stop.tar.zst", base);
    ASSERT_EQ(sh("mkdir -p '%s' && cd '%s' && ln -s ../../../../outside escape && head -c 4000000 /dev/urandom > big.bin"
                 " && tar -cf - escape big.bin | zstd -q -1 > '%s'", stop_src, stop_src, stop_zst), 0, "an archive with a refused entry first");
    snprintf(dest, sizeof(dest), "%s/dest-stop", base);
    mkdir(dest, 0755);
    alarm(60); // a decoder that is not stopped ends the test
    ASSERT_EQ(extract_tar_archive(stop_zst, dest), -1, "an extraction that stops early fails");
    alarm(0);

    rm_rf(base);
}

static void test_extract_tar_end_to_end(void) {
    char tmp_base[PATH_MAX];
    snprintf(tmp_base, sizeof(tmp_base), "%s/cortex_tar_test_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(tmp_base) != NULL, "mkdtemp base");

    /* 4a. Valid tar with dotfiles, regular files, and relative alternatives symlink */
    char tar_valid[PATH_MAX], dest_valid[PATH_MAX];
    snprintf(tar_valid, sizeof(tar_valid), "%s/valid.tar", tmp_base);
    snprintf(dest_valid, sizeof(dest_valid), "%s/dest_valid", tmp_base);
    mkdir(dest_valid, 0755);

    int fd = open(tar_valid, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ASSERT_TRUE(fd >= 0, "open valid.tar");
    char blk[512];
    const char *bashrc_content = "export PATH=/usr/bin:/bin\n";
    init_tar_header(blk, "./.bashrc", NULL, 0644, strlen(bashrc_content), '0', NULL);
    write(fd, blk, 512);
    write_padded_data(fd, bashrc_content, strlen(bashrc_content));

    const char *mawk_content = "mawk-binary";
    init_tar_header(blk, "./usr/bin/mawk", NULL, 0755, strlen(mawk_content), '0', NULL);
    write(fd, blk, 512);
    write_padded_data(fd, mawk_content, strlen(mawk_content));

    init_tar_header(blk, "./etc/alternatives/awk", NULL, 0777, 0, '2', "../../usr/bin/mawk");
    write(fd, blk, 512);

    init_tar_header(blk, "./a/.../file.txt", NULL, 0644, 2, '0', NULL);
    write(fd, blk, 512);
    write_padded_data(fd, "ok", 2);

    write_eof_blocks(fd);
    close(fd);

    ASSERT_EQ(extract_tar_archive(tar_valid, dest_valid), 0, "valid tar must extract with 0");

    char check_path[PATH_MAX];
    struct stat st;
    snprintf(check_path, sizeof(check_path), "%s/.bashrc", dest_valid);
    ASSERT_EQ(lstat(check_path, &st), 0, ".bashrc must exist (not stripped to bashrc)");

    snprintf(check_path, sizeof(check_path), "%s/a/.../file.txt", dest_valid);
    ASSERT_EQ(lstat(check_path, &st), 0, "a/.../file.txt must exist");

    snprintf(check_path, sizeof(check_path), "%s/etc/alternatives/awk", dest_valid);
    ASSERT_EQ(lstat(check_path, &st), 0, "etc/alternatives/awk symlink must exist");
    ASSERT_TRUE(S_ISLNK(st.st_mode), "etc/alternatives/awk must be a symlink");

    /* 4b. Escaping symlink tar must return -1 */
    char tar_escape[PATH_MAX], dest_escape[PATH_MAX];
    snprintf(tar_escape, sizeof(tar_escape), "%s/escape.tar", tmp_base);
    snprintf(dest_escape, sizeof(dest_escape), "%s/dest_escape", tmp_base);
    mkdir(dest_escape, 0755);

    fd = open(tar_escape, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ASSERT_TRUE(fd >= 0, "open escape.tar");
    init_tar_header(blk, "etc/alternatives/awk", NULL, 0777, 0, '2', "../../../etc/passwd");
    write(fd, blk, 512);
    write_eof_blocks(fd);
    close(fd);

    ASSERT_EQ(extract_tar_archive(tar_escape, dest_escape), -1, "escaping symlink tar must return -1");

    /* 4c. Symlinked-parent traversal tar must return -1 */
    char tar_symparent[PATH_MAX], dest_symparent[PATH_MAX], outside_dir[PATH_MAX];
    snprintf(tar_symparent, sizeof(tar_symparent), "%s/symparent.tar", tmp_base);
    snprintf(dest_symparent, sizeof(dest_symparent), "%s/dest_symparent", tmp_base);
    snprintf(outside_dir, sizeof(outside_dir), "%s/outside", tmp_base);
    mkdir(dest_symparent, 0755);
    mkdir(outside_dir, 0755);

    /* Create a pre-existing or in-archive symlink parent -> .. or outside_dir */
    fd = open(tar_symparent, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ASSERT_TRUE(fd >= 0, "open symparent.tar");
    init_tar_header(blk, "a/sub", NULL, 0777, 0, '2', "..");
    write(fd, blk, 512);
    init_tar_header(blk, "a/sub/evil.txt", NULL, 0644, 4, '0', NULL);
    write(fd, blk, 512);
    write_padded_data(fd, "evil", 4);
    write_eof_blocks(fd);
    close(fd);

    ASSERT_EQ(extract_tar_archive(tar_symparent, dest_symparent), -1,
              "symlinked-parent traversal tar must return -1");

    /* 4d. Truncated tar must return -1 */
    char tar_trunc[PATH_MAX], dest_trunc[PATH_MAX];
    snprintf(tar_trunc, sizeof(tar_trunc), "%s/trunc.tar", tmp_base);
    snprintf(dest_trunc, sizeof(dest_trunc), "%s/dest_trunc", tmp_base);
    mkdir(dest_trunc, 0755);

    fd = open(tar_trunc, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ASSERT_TRUE(fd >= 0, "open trunc.tar");
    init_tar_header(blk, "truncated.bin", NULL, 0644, 2048, '0', NULL);
    write(fd, blk, 512);
    write(fd, "short", 5); /* Truncated payload! */
    close(fd);

    ASSERT_EQ(extract_tar_archive(tar_trunc, dest_trunc), -1, "truncated tar must return -1");

    /* A whole entry, and then the stream ends without the archive's end marker: cut off */
    fd = open(tar_trunc, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ASSERT_TRUE(fd >= 0, "open trunc.tar again");
    init_tar_header(blk, "whole.txt", NULL, 0644, 2, '0', NULL);
    write(fd, blk, 512);
    memset(blk, 0, 512);
    memcpy(blk, "ok", 2);
    write(fd, blk, 512);
    close(fd);
    ASSERT_EQ(extract_tar_archive(tar_trunc, dest_trunc), -1, "a tar without its end marker is incomplete");

    /* 4e. A directory entry where a symlink already is (the app links dev/shm to /tmp/shm before
     * extracting): the symlink becomes a directory, nothing is written through it, and the rest
     * of the archive is extracted. */
    char tar_dirlink[PATH_MAX], dest_dirlink[PATH_MAX], link_target[PATH_MAX];
    snprintf(tar_dirlink, sizeof(tar_dirlink), "%s/dirlink.tar", tmp_base);
    snprintf(dest_dirlink, sizeof(dest_dirlink), "%s/dest_dirlink", tmp_base);
    snprintf(link_target, sizeof(link_target), "%s/shm_outside", tmp_base);
    mkdir(dest_dirlink, 0755);
    mkdir(link_target, 0755);
    snprintf(check_path, sizeof(check_path), "%s/dev", dest_dirlink);
    mkdir(check_path, 0755);
    snprintf(check_path, sizeof(check_path), "%s/dev/shm", dest_dirlink);
    ASSERT_EQ(symlink(link_target, check_path), 0, "pre-existing absolute dev/shm symlink");

    fd = open(tar_dirlink, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ASSERT_TRUE(fd >= 0, "open dirlink.tar");
    init_tar_header(blk, "./dev/", NULL, 0755, 0, '5', NULL);
    write(fd, blk, 512);
    init_tar_header(blk, "./dev/shm/", NULL, 01777, 0, '5', NULL);
    write(fd, blk, 512);
    init_tar_header(blk, "./dev/shm/inside.txt", NULL, 0644, 2, '0', NULL);
    write(fd, blk, 512);
    write_padded_data(fd, "ok", 2);
    init_tar_header(blk, "./usr/bin/after", NULL, 0755, 2, '0', NULL);
    write(fd, blk, 512);
    write_padded_data(fd, "ok", 2);
    init_tar_header(blk, "./etc/sudoers", NULL, 0440, 2, '0', NULL);
    write(fd, blk, 512);
    write_padded_data(fd, "ok", 2);
    /* a hard link entry: a link where the system allows one, else a relative symlink */
    init_tar_header(blk, "./usr/bin/after-too", NULL, 0755, 0, '1', "./usr/bin/after");
    write(fd, blk, 512);
    write_eof_blocks(fd);
    close(fd);

    ASSERT_EQ(extract_tar_archive(tar_dirlink, dest_dirlink), 0, "a directory entry replaces a symlink in its place");
    snprintf(check_path, sizeof(check_path), "%s/dev/shm", dest_dirlink);
    ASSERT_EQ(lstat(check_path, &st), 0, "dev/shm exists");
    ASSERT_TRUE(S_ISDIR(st.st_mode), "dev/shm is a real directory now");
    snprintf(check_path, sizeof(check_path), "%s/dev/shm/inside.txt", dest_dirlink);
    ASSERT_EQ(lstat(check_path, &st), 0, "dev/shm/inside.txt is in the rootfs");
    snprintf(check_path, sizeof(check_path), "%s/inside.txt", link_target);
    ASSERT_TRUE(lstat(check_path, &st) != 0, "nothing was written through the old symlink");
    snprintf(check_path, sizeof(check_path), "%s/usr/bin/after", dest_dirlink);
    ASSERT_EQ(lstat(check_path, &st), 0, "the entries after it are extracted");
    ASSERT_EQ(st.st_mode & 0777, 0755, "a file keeps its mode from the archive");
    snprintf(check_path, sizeof(check_path), "%s/etc/sudoers", dest_dirlink);
    ASSERT_EQ(lstat(check_path, &st), 0, "etc/sudoers is extracted");
    ASSERT_EQ(st.st_mode & 0777, 0640, "the owner (root here) can always read and write");
    snprintf(check_path, sizeof(check_path), "%s/usr/bin/after-too", dest_dirlink);
    ASSERT_EQ(stat(check_path, &st), 0, "the hard link entry leads to the file");
    ASSERT_EQ(st.st_size, 2, "with its content");

    rm_rf(tmp_base);
}

/* 5. Test check_elf_dynamic */
static void test_check_elf_dynamic(void) {
    char tmp_elf[PATH_MAX];
    snprintf(tmp_elf, sizeof(tmp_elf), "%s/cortex_elf_test_XXXXXX", get_test_tmp_dir());
    int fd = mkstemp(tmp_elf);
    ASSERT_TRUE(fd >= 0, "mkstemp elf");
    unlink(tmp_elf);

    /* 5a. Valid 64-bit little-endian ELF with PT_INTERP */
    unsigned char elf64[128];
    memset(elf64, 0, sizeof(elf64));
    elf64[0] = 0x7f; elf64[1] = 'E'; elf64[2] = 'L'; elf64[3] = 'F';
    elf64[4] = 2; /* ELFCLASS64 */
    elf64[5] = 1; /* ELFDATA2LSB */
    uint64_t phoff64 = 64;
    uint16_t phentsize64 = 56;
    uint16_t phnum64 = 1;
    memcpy(elf64 + 32, &phoff64, sizeof(phoff64));
    memcpy(elf64 + 54, &phentsize64, sizeof(phentsize64));
    memcpy(elf64 + 56, &phnum64, sizeof(phnum64));
    uint32_t pt_interp = 3; /* PT_INTERP */
    memcpy(elf64 + 64, &pt_interp, sizeof(pt_interp));

    ftruncate(fd, 0);
    lseek(fd, 0, SEEK_SET);
    write(fd, elf64, sizeof(elf64));
    ASSERT_EQ(check_elf_dynamic(fd, elf64, 64), 1, "valid 64-bit dynamic ELF must return 1");

    /* 5b. Valid 32-bit little-endian ELF with PT_INTERP */
    unsigned char elf32[96];
    memset(elf32, 0, sizeof(elf32));
    elf32[0] = 0x7f; elf32[1] = 'E'; elf32[2] = 'L'; elf32[3] = 'F';
    elf32[4] = 1; /* ELFCLASS32 */
    elf32[5] = 1; /* ELFDATA2LSB */
    uint32_t phoff32 = 52;
    uint16_t phentsize32 = 32;
    uint16_t phnum32 = 1;
    memcpy(elf32 + 28, &phoff32, sizeof(phoff32));
    memcpy(elf32 + 42, &phentsize32, sizeof(phentsize32));
    memcpy(elf32 + 44, &phnum32, sizeof(phnum32));
    memcpy(elf32 + 52, &pt_interp, sizeof(pt_interp));

    ftruncate(fd, 0);
    lseek(fd, 0, SEEK_SET);
    write(fd, elf32, sizeof(elf32));
    ASSERT_EQ(check_elf_dynamic(fd, elf32, 52), 1, "valid 32-bit dynamic ELF must return 1");

    /* 5c. Malformed e_phentsize = 1 (underflow attack) */
    uint16_t bad_phentsize = 1;
    memcpy(elf64 + 54, &bad_phentsize, sizeof(bad_phentsize));
    ASSERT_EQ(check_elf_dynamic(fd, elf64, 64), 0, "malformed e_phentsize=1 must be rejected");

    /* 5d. Malformed e_phentsize = 0 */
    bad_phentsize = 0;
    memcpy(elf64 + 54, &bad_phentsize, sizeof(bad_phentsize));
    ASSERT_EQ(check_elf_dynamic(fd, elf64, 64), 0, "malformed e_phentsize=0 must be rejected");

    /* 5e. phoff overflow (negative off_t when cast) */
    memcpy(elf64 + 54, &phentsize64, sizeof(phentsize64));
    uint64_t bad_phoff = UINT64_MAX - 10;
    memcpy(elf64 + 32, &bad_phoff, sizeof(bad_phoff));
    ASSERT_EQ(check_elf_dynamic(fd, elf64, 64), 0, "overflowing phoff must be rejected");

    close(fd);
}

/* 6. Test find_dynamic_linker cache and cross-arch protection */
static void test_find_dynamic_linker(void) {
    char tmp_root[PATH_MAX];
    snprintf(tmp_root, sizeof(tmp_root), "%s/cortex_ld_test_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(tmp_root) != NULL, "mkdtemp ld root");

    char lib_dir[PATH_MAX], ld_aarch64[PATH_MAX];
    snprintf(lib_dir, sizeof(lib_dir), "%s/lib", tmp_root);
    mkdir(lib_dir, 0755);
    snprintf(ld_aarch64, sizeof(ld_aarch64), "%s/lib/ld-linux-aarch64.so.1", tmp_root);
    int fd = open(ld_aarch64, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    ASSERT_TRUE(fd >= 0, "create ld-linux-aarch64.so.1");
    close(fd);

    /* Create fake arm64 binary (e_machine = 183) and arm32 binary (e_machine = 40) */
    char bin64[PATH_MAX], bin32[PATH_MAX], script[PATH_MAX];
    snprintf(bin64, sizeof(bin64), "%s/bin64", tmp_root);
    snprintf(bin32, sizeof(bin32), "%s/bin32", tmp_root);
    snprintf(script, sizeof(script), "%s/script", tmp_root);

    unsigned char ehdr[20] = {0};
    ehdr[0] = 0x7f; ehdr[1] = 'E'; ehdr[2] = 'L'; ehdr[3] = 'F';
    ehdr[18] = 183; ehdr[19] = 0; /* EM_AARCH64 */
    fd = open(bin64, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    write(fd, ehdr, sizeof(ehdr));
    close(fd);

    ehdr[18] = 40; ehdr[19] = 0; /* EM_ARM */
    fd = open(bin32, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    write(fd, ehdr, sizeof(ehdr));
    close(fd);

    fd = open(script, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    write(fd, "#!/bin/sh\n", 10);
    close(fd);

    char out_ld[PATH_MAX] = {0};
    ASSERT_EQ(hook_find_dynamic_linker(tmp_root, bin64, out_ld, sizeof(out_ld)), 1,
              "arm64 binary must find arm64 dynamic linker");
    ASSERT_STR_EQ(out_ld, ld_aarch64, "matched ld-linux-aarch64.so.1");

    /* Must NOT fall back to 64-bit linker or hit 64-bit cache for 32-bit EM_ARM binary! */
    memset(out_ld, 0, sizeof(out_ld));
    ASSERT_EQ(hook_find_dynamic_linker(tmp_root, bin32, out_ld, sizeof(out_ld)), 0,
              "32-bit EM_ARM binary must NOT poison/hit 64-bit linker cache or fall back to opposite bitness");

    rm_rf(tmp_root);
}

/* 7. Test Issue #7 NSS passwd/group fallback semantics */
static void test_nss_fallback_semantics(void) {
    struct passwd *pw = hook_getpwnam("root");
    ASSERT_TRUE(pw != NULL, "getpwnam('root') must return fallback root entry");
    ASSERT_EQ(pw->pw_uid, 0, "root uid must be 0");
    ASSERT_STR_EQ(pw->pw_name, "root", "root pw_name must be 'root'");

    ASSERT_TRUE(hook_getpwnam("messagebus") == NULL,
                "getpwnam('messagebus') must return NULL when absent from /etc/passwd");
    ASSERT_TRUE(hook_getpwnam("_apt") == NULL,
                "getpwnam('_apt') must return NULL when absent from /etc/passwd");

    struct passwd pwd_buf;
    char str_buf[256];
    struct passwd *pw_res = &pwd_buf;
    ASSERT_EQ(hook_getpwnam_r("messagebus", &pwd_buf, str_buf, sizeof(str_buf), &pw_res), 0,
              "getpwnam_r('messagebus') must return 0 per POSIX when not found");
    ASSERT_TRUE(pw_res == NULL, "getpwnam_r('messagebus') *result must be NULL");

    ASSERT_TRUE(hook_getpwuid(0) != NULL, "getpwuid(0) must return root fallback");
    ASSERT_TRUE(hook_getpwuid(100) == NULL,
                "getpwuid(100) must return NULL so adduser first_avail_uid succeeds");
    ASSERT_EQ(hook_getpwuid_r(100, &pwd_buf, str_buf, sizeof(str_buf), &pw_res), 0,
              "getpwuid_r(100) must return 0");
    ASSERT_TRUE(pw_res == NULL, "getpwuid_r(100) *result must be NULL");

    struct group *gr = hook_getgrnam("root");
    ASSERT_TRUE(gr != NULL, "getgrnam('root') must return fallback root group");
    struct group *gr_ssh = hook_getgrnam("_ssh");
    ASSERT_TRUE(gr_ssh != NULL, "getgrnam('_ssh') must return _ssh group");
    ASSERT_EQ(gr_ssh->gr_gid, 100, "getgrnam('_ssh')->gr_gid must be 100");
    struct group *gr_cortex = hook_getgrnam("cortex");
    ASSERT_TRUE(gr_cortex != NULL, "getgrnam('cortex') must return cortex group");
    struct passwd *pw_ssh = hook_getpwnam("_ssh");
    ASSERT_TRUE(pw_ssh != NULL, "getpwnam('_ssh') must return _ssh user");
    ASSERT_EQ(pw_ssh->pw_uid, 100, "getpwnam('_ssh')->pw_uid must be 100");
    ASSERT_EQ(pw_ssh->pw_gid, 100, "getpwnam('_ssh')->pw_gid must be 100");

    /* sshd's privilege-separated user has root's ids (Cortex cannot drop privileges, and sshd
       checks that it did): the built-in entry, getpwnam_r's, and the one of /etc/passwd */
    struct passwd *pw_sshd = hook_getpwnam("sshd");
    ASSERT_TRUE(pw_sshd != NULL && strcmp(pw_sshd->pw_name, "sshd") == 0, "getpwnam('sshd') finds the user");
    ASSERT_TRUE(pw_sshd->pw_uid == 0 && pw_sshd->pw_gid == 0, "getpwnam('sshd') has root's ids");
    pw_res = &pwd_buf;
    ASSERT_EQ(hook_getpwnam_r("sshd", &pwd_buf, str_buf, sizeof(str_buf), &pw_res), 0, "getpwnam_r('sshd')");
    ASSERT_TRUE(pw_res == &pwd_buf && pwd_buf.pw_uid == 0 && pwd_buf.pw_gid == 0, "getpwnam_r('sshd') has root's ids");
    memset(&pwd_buf, 0, sizeof(pwd_buf));
    pwd_buf.pw_name = (char *)"sshd";
    pwd_buf.pw_uid = 101;
    pwd_buf.pw_gid = 65534;
    g_test_orig_nss_r_ret = 0;
    g_test_orig_nss_r_found = 1;
    ASSERT_EQ(hook_getpwnam_r("sshd", &pwd_buf, str_buf, sizeof(str_buf), &pw_res), 0, "getpwnam_r('sshd') from /etc/passwd");
    ASSERT_TRUE(pwd_buf.pw_uid == 0 && pwd_buf.pw_gid == 0, "the one from /etc/passwd has root's ids too");
    g_test_orig_nss_r_found = 0;
    ASSERT_TRUE(hook_getpwnam("root")->pw_uid == 0 && hook_getpwnam("_ssh")->pw_uid == 100, "other users keep their ids");
    ASSERT_TRUE(hook_getgrnam("messagebus") == NULL,
                "getgrnam('messagebus') must return NULL when absent from /etc/group");
    ASSERT_TRUE(hook_getgrgid(100) == NULL,
                "getgrgid(100) must return NULL when absent from /etc/group");

    /* 7b. Real errors (ERANGE, EIO) from underlying libc *_r must propagate and NOT be masked by synthetic root or 0 */
    struct group grp_buf;
    struct group *gr_res = &grp_buf;
    g_test_orig_nss_r_ret = ERANGE;
    g_test_orig_nss_r_found = 0;

    pw_res = &pwd_buf;
    ASSERT_EQ(hook_getpwnam_r("root", &pwd_buf, str_buf, sizeof(str_buf), &pw_res), ERANGE,
              "getpwnam_r('root') must propagate ERANGE from orig_getpwnam_r instead of returning synthetic root");
    ASSERT_TRUE(pw_res == NULL, "getpwnam_r('root') *result must be NULL on ERANGE");

    pw_res = &pwd_buf;
    ASSERT_EQ(hook_getpwnam_r("messagebus", &pwd_buf, str_buf, sizeof(str_buf), &pw_res), ERANGE,
              "getpwnam_r('messagebus') must propagate ERANGE instead of masking as not-found 0");
    ASSERT_TRUE(pw_res == NULL, "getpwnam_r('messagebus') *result must be NULL on ERANGE");

    pw_res = &pwd_buf;
    ASSERT_EQ(hook_getpwuid_r(0, &pwd_buf, str_buf, sizeof(str_buf), &pw_res), ERANGE,
              "getpwuid_r(0) must propagate ERANGE from orig_getpwuid_r");
    ASSERT_TRUE(pw_res == NULL, "getpwuid_r(0) *result must be NULL on ERANGE");

    gr_res = &grp_buf;
    ASSERT_EQ(hook_getgrnam_r("root", &grp_buf, str_buf, sizeof(str_buf), &gr_res), ERANGE,
              "getgrnam_r('root') must propagate ERANGE from orig_getgrnam_r");
    ASSERT_TRUE(gr_res == NULL, "getgrnam_r('root') *result must be NULL on ERANGE");

    gr_res = &grp_buf;
    ASSERT_EQ(hook_getgrgid_r(0, &grp_buf, str_buf, sizeof(str_buf), &gr_res), ERANGE,
              "getgrgid_r(0) must propagate ERANGE from orig_getgrgid_r");
    ASSERT_TRUE(gr_res == NULL, "getgrgid_r(0) *result must be NULL on ERANGE");

    g_test_orig_nss_r_ret = EIO;
    pw_res = &pwd_buf;
    ASSERT_EQ(hook_getpwnam_r("root", &pwd_buf, str_buf, sizeof(str_buf), &pw_res), EIO,
              "getpwnam_r('root') must propagate EIO from orig_getpwnam_r");
    ASSERT_TRUE(pw_res == NULL, "getpwnam_r('root') *result must be NULL on EIO");

    /* Restore ENOENT (not-found) and verify root fallback still works */
    g_test_orig_nss_r_ret = ENOENT;
    ASSERT_EQ(hook_getpwnam_r("root", &pwd_buf, str_buf, sizeof(str_buf), &pw_res), 0,
              "getpwnam_r('root') must fall back to synthetic root on ENOENT");
    ASSERT_TRUE(pw_res == &pwd_buf, "getpwnam_r('root') *result must point to pwd_buf on ENOENT");
    g_test_orig_nss_r_ret = 0;
}

/* 8. Test SIGSYS Linux 5.1+ range (424..511) and close_all_inherited_fds */
static void test_sigsys_and_close_fds(void) {
    ASSERT_EQ(is_handled_sigsys_syscall(424), 1, "pidfd_send_signal (424) must be handled");
    ASSERT_EQ(is_handled_sigsys_syscall(435), 1, "clone3 (435) must be handled");
    ASSERT_EQ(is_handled_sigsys_syscall(439), 1, "faccessat2 (439) must be handled");
    ASSERT_EQ(is_handled_sigsys_syscall(449), 1, "futex_waitv (449) must be handled");
    ASSERT_EQ(is_handled_sigsys_syscall(462), 1, "mseal (462) must be handled");
    ASSERT_EQ(is_handled_sigsys_syscall(511), 1, "upper bound 511 must be handled");
    ASSERT_EQ(is_handled_sigsys_syscall(512), 0, "512 must not be handled");
    ASSERT_EQ(is_handled_sigsys_syscall(423), 0, "423 must not be handled");
    ASSERT_EQ(is_handled_sigsys_syscall(1), 0, "syscall 1 must not be handled");

#if defined(__aarch64__)
    ASSERT_EQ(is_handled_sigsys_syscall(99), 1, "set_robust_list (99) must be handled on aarch64");
    ASSERT_EQ(is_handled_sigsys_syscall(146), 1, "setuid (146) must be handled on aarch64");
    ASSERT_EQ(is_sigsys_synthetic_success_syscall(99), 1, "set_robust_list (99) must succeed synthetically");
    ASSERT_EQ(is_sigsys_synthetic_success_syscall(146), 1, "setuid (146) must succeed synthetically");
    ASSERT_EQ(is_sigsys_synthetic_success_syscall(435), 0, "clone3 (435) must not succeed synthetically (-ENOSYS)");
#endif

    int dup_fd = dup(2);
    ASSERT_TRUE(dup_fd >= 3, "dup(2) must return fd >= 3");
    close_all_inherited_fds(dup_fd + 1);
    ASSERT_EQ(fcntl(dup_fd, F_GETFD), -1, "dup_fd must be closed by close_all_inherited_fds");
    ASSERT_TRUE(fcntl(2, F_GETFD) != -1, "stderr (fd 2) must remain open");

    /* Descriptors far apart (the open ones are listed, not every number tried); none at or above
     * max_fd is touched. */
    ASSERT_EQ(dup2(2, 900), 900, "dup2 to 900");
    ASSERT_EQ(dup2(2, 4000), 4000, "dup2 to 4000");
    ASSERT_EQ(dup2(2, 5000), 5000, "dup2 to 5000");
    close_all_inherited_fds(5000);
    ASSERT_EQ(fcntl(900, F_GETFD), -1, "fd 900 is closed");
    ASSERT_EQ(fcntl(4000, F_GETFD), -1, "fd 4000 is closed");
    ASSERT_TRUE(fcntl(5000, F_GETFD) != -1, "fd 5000 (max_fd) stays open");
    ASSERT_TRUE(fcntl(2, F_GETFD) != -1, "stderr stays open");
    close(5000);
}

/* Forgets this process' mapping of the hard link table, as a new process starts without one. */
static void hl_reset_for_test(void) {
    if (g_hl_table) munmap(g_hl_table, CORTEX_HL_MAP_SIZE);
    g_hl_table = NULL;
    g_hl_shared = 0;
    g_hl_next_try = 0;
}

/* 9. Test emulated hardlink and st_nlink reporting (fixing groupadd/shadow /etc/group.lock failure) */
static void test_hardlink_emulation_and_st_nlink(void) {
    const char *tmp = get_test_tmp_dir();
    char file_a[PATH_MAX], file_b[PATH_MAX];
    snprintf(file_a, sizeof(file_a), "%s/cortex_hl_test_a_%d.tmp", tmp, getpid());
    snprintf(file_b, sizeof(file_b), "%s/cortex_hl_test_b_%d.lock", tmp, getpid());

    hook_unlink(file_a);
    hook_unlink(file_b);

    int fd = open(file_a, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    ASSERT_TRUE(fd >= 0, "open file_a must succeed");
    const char *content = "12345\n";
    ssize_t nw = write(fd, content, strlen(content));
    ASSERT_EQ(nw, (ssize_t)strlen(content), "write to file_a must match");
    close(fd);

    // Call hook_link (which uses cortex_emulate_hardlink on Android/EACCES)
    int lres = hook_link(file_a, file_b);
    ASSERT_EQ(lres, 0, "hook_link(file_a, file_b) must succeed");

    // Existing link destination must fail with EEXIST
    int lres_exist = hook_link(file_a, file_b);
    ASSERT_EQ(lres_exist, -1, "linking over existing file_b must fail");
    ASSERT_EQ(errno, EEXIST, "linking over existing file_b must set errno=EEXIST");

    // hook_stat(file_a) must report st_nlink == 2 (critical for shadow check_link_count!)
    struct stat st_a;
    memset(&st_a, 0, sizeof(st_a));
    ASSERT_EQ(hook_stat(file_a, &st_a), 0, "hook_stat(file_a) must succeed");
    ASSERT_EQ(st_a.st_nlink, 2, "hook_stat(file_a)->st_nlink must be 2 for shadow link count check");

    // hook_stat(file_b) must report st_nlink == 2
    struct stat st_b;
    memset(&st_b, 0, sizeof(st_b));
    ASSERT_EQ(hook_stat(file_b, &st_b), 0, "hook_stat(file_b) must succeed");
    ASSERT_EQ(st_b.st_nlink, 2, "hook_stat(file_b)->st_nlink must be 2");

    // Repeated stat calls must NEVER deadlock or hang
    for (int rep = 0; rep < 5; rep++) {
        struct stat st_rep;
        ASSERT_EQ(hook_stat(file_b, &st_rep), 0, "repeated hook_stat(file_b) must succeed without deadlock");
        ASSERT_EQ(st_rep.st_nlink, 2, "repeated hook_stat(file_b)->st_nlink must remain 2");
    }

    // shadow's sequence unlinks file_a, leaving file_b intact
    ASSERT_EQ(hook_unlink(file_a), 0, "hook_unlink(file_a) must succeed");

    // file_b must still exist, be readable, and contain the original data!
    int fd_b = open(file_b, O_RDONLY);
    ASSERT_TRUE(fd_b >= 0, "open(file_b) after unlinking file_a must succeed (regular file, not broken symlink)");
    char read_buf[32] = {0};
    ssize_t nr = read(fd_b, read_buf, sizeof(read_buf) - 1);
    ASSERT_EQ(nr, (ssize_t)strlen(content), "read from file_b must match original content");
    ASSERT_STR_EQ(read_buf, content, "content in file_b must match original content");
    close(fd_b);

    ASSERT_EQ(hook_unlink(file_b), 0, "hook_unlink(file_b) must succeed");

    // Test git-clone style linkat (loose objects: tmp_obj -> real_obj, then unlink tmp_obj)
    char dir_objs[PATH_MAX], tmp_obj[PATH_MAX], real_obj[PATH_MAX];
    snprintf(dir_objs, sizeof(dir_objs), "%s/cortex_git_test_%d", tmp, getpid());
    mkdir(dir_objs, 0700);
    snprintf(tmp_obj, sizeof(tmp_obj), "%s/tmp_obj_%d", dir_objs, getpid());
    snprintf(real_obj, sizeof(real_obj), "%s/real_obj_%d", dir_objs, getpid());
    int fd_tmp = open(tmp_obj, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    ASSERT_TRUE(fd_tmp >= 0, "open tmp_obj must succeed");
    const char *git_blob = "blob 14\0hello world 123";
    write(fd_tmp, git_blob, 23);
    close(fd_tmp);

    int dirfd = open(dir_objs, O_RDONLY | O_DIRECTORY);
    ASSERT_TRUE(dirfd >= 0, "open dir_objs must succeed");
    char base_tmp[64], base_real[64];
    snprintf(base_tmp, sizeof(base_tmp), "tmp_obj_%d", getpid());
    snprintf(base_real, sizeof(base_real), "real_obj_%d", getpid());

    int lres_at = hook_linkat(dirfd, base_tmp, dirfd, base_real, 0);
    ASSERT_EQ(lres_at, 0, "hook_linkat with dirfd must succeed");
    close(dirfd);

    // Git immediately unlinks the temporary object
    ASSERT_EQ(hook_unlink(tmp_obj), 0, "unlinking tmp_obj must succeed");

    // Real object must be intact, NOT a dangling symlink!
    int fd_real = open(real_obj, O_RDONLY);
    ASSERT_TRUE(fd_real >= 0, "open real_obj after unlinking tmp_obj must succeed (not dangling symlink)");
    char git_read[32] = {0};
    ssize_t gnr = read(fd_real, git_read, sizeof(git_read));
    ASSERT_EQ(gnr, 23, "read from real_obj must match git blob length");
    ASSERT_EQ(memcmp(git_read, git_blob, 23), 0, "git blob data must match perfectly");
    close(fd_real);
    hook_unlink(real_obj);
    rmdir(dir_objs);

    // Test lckpwdf and ulckpwdf hooks for shadow suite locking
    ASSERT_EQ(hook_lckpwdf(), 0, "hook_lckpwdf() must return 0");
    ASSERT_EQ(hook_ulckpwdf(), 0, "hook_ulckpwdf() must return 0");
}

/* 9b. The copy path itself (what Android takes): link counts, shared inode, relative names, removal */
static void test_emulated_hardlink_groups(void) {
    const char *tmp = get_test_tmp_dir();
    char dir[PATH_MAX], a[PATH_MAX], b[PATH_MAX], c[PATH_MAX], d[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/cortex_hlg_%d", tmp, getpid());
    rm_rf(dir);
    ASSERT_EQ(mkdir(dir, 0700), 0, "mkdir test dir");
    snprintf(a, sizeof(a), "%s/a", dir);
    snprintf(b, sizeof(b), "%s/b", dir);
    snprintf(c, sizeof(c), "%s/c", dir);
    snprintf(d, sizeof(d), "%s/d", dir);

    int fd = open(a, O_CREAT | O_WRONLY | O_TRUNC, 0640);
    ASSERT_TRUE(fd >= 0, "create a");
    ASSERT_EQ(write(fd, "data", 4), 4, "write a");
    close(fd);
    struct timespec old_times[2] = { { 1600000000, 0 }, { 1600000000, 0 } };
    ASSERT_EQ(utimensat(AT_FDCWD, a, old_times, 0), 0, "set an old mtime on a");
    struct stat plain;
    ASSERT_EQ(stat(a, &plain), 0, "stat a");

    // a -> b by absolute name, then b -> c relative to a directory descriptor
    ASSERT_EQ(cortex_emulate_hardlink(a, b), 0, "emulated link a -> b");
    int dirfd = open(dir, O_RDONLY | O_DIRECTORY);
    ASSERT_TRUE(dirfd >= 0, "open dir");
    ASSERT_EQ(cortex_emulate_hardlinkat(dirfd, "b", dirfd, "c"), 0, "emulated link b -> c (relative)");
    /* 1.30.3: a name that is there is EEXIST, also a symbolic link or a .lock file (it was removed) */
    {
        char lk[PATH_MAX], sl[PATH_MAX], src[PATH_MAX];
        snprintf(src, sizeof(src), "%s/src", dir);
        int sfd = open(src, O_CREAT | O_WRONLY | O_TRUNC, 0644);
        ASSERT_TRUE(sfd >= 0 && write(sfd, "data", 4) == 4, "create src");
        close(sfd);
        snprintf(lk, sizeof(lk), "%s/x.lock", dir);
        int lfd = open(lk, O_CREAT | O_WRONLY | O_TRUNC, 0644);
        ASSERT_TRUE(lfd >= 0, "create a lock file");
        close(lfd);
        errno = 0;
        ASSERT_TRUE(cortex_emulate_hardlink(src, lk) != 0 && errno == EEXIST, "a lock file that is there is not taken over");
        snprintf(sl, sizeof(sl), "%s/dangling", dir);
        ASSERT_EQ(symlink("/nonexistent", sl), 0, "a dangling link");
        errno = 0;
        ASSERT_TRUE(cortex_emulate_hardlink(src, sl) != 0 && errno == EEXIST, "a dangling link that is there is not removed");
        /* linking a symbolic link links the link */
        char sl2[PATH_MAX];
        snprintf(sl2, sizeof(sl2), "%s/dangling2", dir);
        ASSERT_EQ(cortex_emulate_hardlink(sl, sl2), 0, "a link of a dangling link");
        char tb[64];
        ssize_t tn = readlink(sl2, tb, sizeof(tb) - 1);
        ASSERT_TRUE(tn == 12 && memcmp(tb, "/nonexistent", 12) == 0, "it points where the first one does");
        unlink(lk);
        unlink(sl);
        unlink(sl2);
        /* AT_EMPTY_PATH: the file of a descriptor */
        char ep[PATH_MAX];
        snprintf(ep, sizeof(ep), "%s/fromfd", dir);
        int afd = open(src, O_RDONLY);
        ASSERT_EQ(cortex_emulate_hardlinkat_flags(afd, "", AT_FDCWD, ep, AT_EMPTY_PATH), 0, "AT_EMPTY_PATH links the descriptor's file");
        close(afd);
        struct stat es;
        ASSERT_TRUE(stat(ep, &es) == 0 && es.st_size == 4, "with its content");
        ASSERT_EQ(hook_unlink(ep), 0, "unlink fromfd");
        ASSERT_EQ(hook_unlink(src), 0, "unlink src");
    }

    struct stat sa, sb, sc;
    ASSERT_EQ(hook_stat(a, &sa), 0, "stat a");
    ASSERT_EQ(hook_stat(b, &sb), 0, "stat b");
    ASSERT_EQ(hook_stat(c, &sc), 0, "stat c");
    ASSERT_EQ(sa.st_nlink, 3, "a counts all three names");
    ASSERT_EQ(sb.st_nlink, 3, "b counts all three names");
    ASSERT_EQ(sc.st_nlink, 3, "c (linked through a relative name) counts all three names");
    ASSERT_EQ(sb.st_ino, plain.st_ino, "b reports the inode of a");
    ASSERT_EQ(sc.st_ino, plain.st_ino, "c reports the inode of a");
    ASSERT_EQ(sc.st_mtime, 1600000000, "the copy keeps the modification time of the original");
    ASSERT_EQ(sc.st_mode & 0777, 0640, "the copy keeps the mode");

    // fstat of an open copy matches too
    int fdc = open(c, O_RDONLY);
    ASSERT_TRUE(fdc >= 0, "open c");
    struct stat sfd;
    ASSERT_EQ(fstat(fdc, &sfd), 0, "fstat c");
    apply_emulated_hardlink(&sfd);
    ASSERT_EQ(sfd.st_nlink, 3, "fstat of c counts all three names");
    close(fdc);

    // Removing a name lowers the count of the others
    ASSERT_EQ(hook_unlink(a), 0, "unlink a");
    ASSERT_EQ(hook_stat(b, &sb), 0, "stat b after a went away");
    ASSERT_EQ(sb.st_nlink, 2, "b and c are left");
    ASSERT_EQ(hook_stat(c, &sc), 0, "stat c after a went away");
    ASSERT_TRUE(sb.st_ino != plain.st_ino && sb.st_ino == sc.st_ino, "with a gone, b and c report one of theirs");
    dev_t hl_dev = 0;
    ino_t hl_ino = 0;
    ASSERT_EQ(lookup_emulated_hardlink_at(dirfd, "b", &hl_dev, &hl_ino), 1, "b, named relative to the directory, is found");
    ASSERT_EQ(lookup_emulated_hardlink_at(dirfd, "missing", &hl_dev, &hl_ino), 0, "a missing name is not");
    ASSERT_EQ(hook_unlink(b), 0, "unlink b");
    ASSERT_EQ(hook_stat(c, &sc), 0, "stat c");
    ASSERT_EQ(sc.st_nlink, 1, "the last copy is a plain file again");
    ASSERT_TRUE(sc.st_ino != plain.st_ino, "and reports its own inode");
    ASSERT_EQ(hardlinks_maybe_any(), 0, "nothing is tracked any more");

    // Many links in one process (dpkg unpacking a package full of hard links) are all kept
    for (int i = 0; i < 300; i++) {
        snprintf(d, sizeof(d), "%s/many_%d", dir, i);
        ASSERT_EQ(cortex_emulate_hardlink(c, d), 0, "emulated link c -> many_i");
    }
    ASSERT_EQ(hook_stat(c, &sc), 0, "stat c");
    ASSERT_EQ(sc.st_nlink, 301, "all 300 copies and c are counted");

    close(dirfd);
    rm_rf(dir);
    hl_reset_for_test();
}

/* 9c. When the original of a group goes, the copies left report one of theirs: its inode number can
 * be given to a new file, which must not join them */
static void test_emulated_hardlink_original_removed(void) {
    const char *tmp = get_test_tmp_dir();
    char dir[PATH_MAX], a[PATH_MAX], b[PATH_MAX], e[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/cortex_hlo_%d", tmp, getpid());
    rm_rf(dir);
    ASSERT_EQ(mkdir(dir, 0700), 0, "mkdir test dir");
    snprintf(a, sizeof(a), "%s/a", dir);
    snprintf(b, sizeof(b), "%s/b", dir);
    snprintf(e, sizeof(e), "%s/e", dir);
    hl_reset_for_test();

    int fd = open(a, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    ASSERT_TRUE(fd >= 0, "create a");
    ASSERT_EQ(write(fd, "data", 4), 4, "write a");
    close(fd);
    struct stat sa, sb, se, real_b, real_e;
    ASSERT_EQ(stat(a, &sa), 0, "stat a");
    ASSERT_EQ(cortex_emulate_hardlink(a, b), 0, "link a -> b");
    ASSERT_EQ(cortex_emulate_hardlink(a, e), 0, "link a -> e");
    ASSERT_EQ(stat(b, &real_b), 0, "the real inode of b");
    ASSERT_EQ(stat(e, &real_e), 0, "the real inode of e");
    ASSERT_EQ(hook_unlink(a), 0, "remove the original");

    ASSERT_EQ(hook_stat(b, &sb), 0, "stat b");
    ASSERT_EQ(hook_stat(e, &se), 0, "stat e");
    ASSERT_EQ(sb.st_nlink, 2, "b and e are left");
    // Which of the two the group takes depends on where the table keeps them
    ASSERT_TRUE(sb.st_ino == real_b.st_ino || sb.st_ino == real_e.st_ino,
                "the group reports the inode of a copy left, not the removed one's");
    ASSERT_EQ(se.st_ino, sb.st_ino, "b and e report the same inode");

    // A new file c gets the inode number of the removed a and is linked to d
    struct stat c = sa, d = sa;
    c.st_mtim.tv_sec = sa.st_mtim.tv_sec + 100;
    d.st_mtim = c.st_mtim;
    d.st_ino = (ino_t)0x7ffffff0;
    register_emulated_hardlink(&c, &d);
    ASSERT_EQ(hook_stat(b, &sb), 0, "stat b");
    ASSERT_EQ(sb.st_nlink, 2, "b's group still has two copies");
    struct stat sd = d;
    sd.st_nlink = 1;
    apply_emulated_hardlink(&sd);
    ASSERT_EQ(sd.st_nlink, 2, "c and d form a group of their own");
    ASSERT_EQ(sd.st_ino, sa.st_ino, "which reports c's inode");

    rm_rf(dir);
    hl_reset_for_test();
}

/* 9c. The table of emulated links is shared by the processes of a rootfs and outlives them */
static void test_emulated_hardlinks_shared(void) {
    char saved_root[PATH_MAX];
    size_t saved_len = g_cortex_root_len;
    memcpy(saved_root, g_cortex_root, sizeof(saved_root));
    const char *tmp = get_test_tmp_dir();
    char root[PATH_MAX], lib[PATH_MAX], table[PATH_MAX], a[PATH_MAX], b[PATH_MAX], c[PATH_MAX];
    snprintf(root, sizeof(root), "%s/cortex_hls_%d", tmp, getpid());
    rm_rf(root);
    ASSERT_EQ(mkdir(root, 0700), 0, "mkdir rootfs");
    snprintf(lib, sizeof(lib), "%s/var", root);
    mkdir(lib, 0700);
    snprintf(lib, sizeof(lib), "%s/var/lib", root);
    mkdir(lib, 0700);
    snprintf(table, sizeof(table), "%s/var/lib/cortex/hardlinks", root);
    snprintf(a, sizeof(a), "%s/a", root);
    snprintf(b, sizeof(b), "%s/b", root);
    snprintf(c, sizeof(c), "%s/c", root);
    // A stat() before the rootfs is known does not put off looking for the table
    cortex_set_root("", 0);
    hl_reset_for_test();
    ASSERT_EQ(hardlinks_maybe_any(), 0, "no table without a rootfs");
    ASSERT_EQ(g_hl_next_try, 0, "and no wait for one");
    cortex_set_root(root, strlen(root));
    hl_reset_for_test();

    int fd = open(a, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    ASSERT_TRUE(fd >= 0, "create a");
    ASSERT_EQ(write(fd, "pid\n", 4), 4, "write a");
    close(fd);
    struct stat plain, sa, sb;
    ASSERT_EQ(stat(a, &plain), 0, "stat a");
    ASSERT_EQ(hardlinks_maybe_any(), 0, "no table before the first link");

    // ln a b in one process...
    pid_t pid = fork();
    if (pid == 0) _exit(cortex_emulate_hardlink(a, b) == 0 ? 0 : 1);
    int status = 0;
    waitpid(pid, &status, 0);
    ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0, "a child process links a to b");
    ASSERT_TRUE(stat(table, &sb) == 0 && (size_t)sb.st_size == CORTEX_HL_MAP_SIZE && CORTEX_HL_MAP_SIZE % 65536 == 0, "the table file is made in the rootfs, in whole 64 KB");

    // A stat() while the table's lock is held (this library's fstat() inside the table's own set-up,
    // or a child forked while another thread held it) finds no table instead of waiting forever
    hl_reset_for_test();
    pthread_mutex_lock(&g_hardlinks_lock);
    int any = hardlinks_maybe_any();
    pthread_mutex_unlock(&g_hardlinks_lock);
    ASSERT_EQ(any, 0, "a reader does not wait for the lock");
    ASSERT_EQ(hardlinks_maybe_any(), 1, "and finds the table once the lock is free");

    // ...and stat a in another (this one looks for the table again after a second; a new process at once)
    hl_reset_for_test();
    ASSERT_EQ(hook_stat(a, &sa), 0, "stat a");
    ASSERT_EQ(sa.st_nlink, 2, "another process sees the link count of a");
    ASSERT_EQ(hook_stat(b, &sb), 0, "stat b");
    ASSERT_EQ(sb.st_nlink, 2, "and of b");
    ASSERT_EQ(sb.st_ino, plain.st_ino, "b reports the inode of a in another process");

    // A third process removes b: this one, which has the table mapped, sees a plain file again
    pid = fork();
    if (pid == 0) _exit(hook_unlink(b) == 0 ? 0 : 1);
    waitpid(pid, &status, 0);
    ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0, "a child process removes b");
    ASSERT_EQ(hook_stat(a, &sa), 0, "stat a");
    ASSERT_EQ(sa.st_nlink, 1, "a is a plain file again");
    ASSERT_EQ(hardlinks_maybe_any(), 0, "nothing is tracked any more");

    // A copy written to no longer shares the original's content: it is a file of its own
    ASSERT_EQ(cortex_emulate_hardlink(a, c), 0, "link a -> c");
    ASSERT_EQ(hook_stat(c, &sb), 0, "stat c");
    ASSERT_EQ(sb.st_nlink, 2, "c is linked");
    struct timespec later[2] = { { 1700000000, 0 }, { 1700000000, 0 } };
    ASSERT_EQ(utimensat(AT_FDCWD, c, later, 0), 0, "c is changed");
    ASSERT_EQ(hook_stat(c, &sb), 0, "stat c");
    ASSERT_EQ(sb.st_nlink, 1, "a changed copy shows a link count of 1");
    ASSERT_TRUE(sb.st_ino != plain.st_ino, "and its own inode");

    // After the app restarts (every process maps the table anew), a still is
    hl_reset_for_test();
    ASSERT_EQ(hook_stat(a, &sa), 0, "stat a");
    ASSERT_EQ(sa.st_nlink, 2, "the link of a is still known");

    // A table of another format is started again
    hl_reset_for_test();
    fd = open(table, O_WRONLY);
    ASSERT_TRUE(fd >= 0, "open the table");
    uint32_t other = 99;
    ASSERT_EQ(pwrite(fd, &other, sizeof(other), 4), (ssize_t)sizeof(other), "write another version");
    close(fd);
    ASSERT_EQ(hardlinks_maybe_any(), 0, "readers ignore a table of another version");
    hl_reset_for_test();
    ASSERT_EQ(cortex_emulate_hardlink(a, b), 0, "link a -> b");
    ASSERT_EQ(hook_stat(b, &sb), 0, "stat b");
    ASSERT_EQ(sb.st_nlink, 2, "a writer starts the table again");

    hl_reset_for_test();
    rm_rf(root);
    cortex_set_root(saved_root, saved_len);
}

/* 9c. DNS servers of both families, queries and replies (the hook's own resolver) */
/* 10b. A program that starts a TCP server tells the app its port and name */
// close_range() and closefrom() leave the ARM translator's memory files out: the parts around them
struct range_record { unsigned int first[8], last[8]; int n; };
static int record_range(unsigned int first, unsigned int last, void *arg) {
    struct range_record *r = (struct range_record *)arg;
    if (r->n < 8) { r->first[r->n] = first; r->last[r->n] = last; }
    r->n++;
    return 0;
}

static void test_close_ranges_keep_translator_files(void) {
    struct range_record r;
    int kept3[] = { 3 };
    memset(&r, 0, sizeof(r));
    for_each_range_without(3, ~0U, kept3, 1, record_range, &r);
    ASSERT_TRUE(r.n == 1 && r.first[0] == 4 && r.last[0] == ~0U, "closefrom(3) around 3: 4 to the end");
    memset(&r, 0, sizeof(r));
    for_each_range_without(0, ~0U, kept3, 1, record_range, &r);
    ASSERT_TRUE(r.n == 2 && r.first[0] == 0 && r.last[0] == 2 && r.first[1] == 4, "0 to the end: 0-2 and 4 on");
    int kept[] = { 3, 7 };
    memset(&r, 0, sizeof(r));
    for_each_range_without(5, 10, kept, 2, record_range, &r);
    ASSERT_TRUE(r.n == 2 && r.first[0] == 5 && r.last[0] == 6 && r.first[1] == 8 && r.last[1] == 10, "5-10 around 7");
    memset(&r, 0, sizeof(r));
    for_each_range_without(3, 3, kept, 2, record_range, &r);
    ASSERT_TRUE(r.n == 0, "only a kept descriptor: nothing to close");
    memset(&r, 0, sizeof(r));
    for_each_range_without(10, 20, kept, 2, record_range, &r);
    ASSERT_TRUE(r.n == 1 && r.first[0] == 10 && r.last[0] == 20, "a range without kept descriptors stays whole");
    memset(&r, 0, sizeof(r));
    for_each_range_without(3, 7, kept, 2, record_range, &r);
    ASSERT_TRUE(r.n == 1 && r.first[0] == 4 && r.last[0] == 6, "kept at both ends: what is between");
    ASSERT_TRUE(!is_kept_fd(3), "without a translator no descriptor is kept");
}

// The app's files look like root's to the programs (the hook says they run as root): git, sshd
// and tmux compare a file's owner with getuid()
static void test_app_files_owned_by_root(void) {
    uid_t saved_uid = g_app_uid;
    gid_t saved_gid = g_app_gid;
    g_app_uid = 10123;
    g_app_gid = 10123;

    uid_t uid = 10123;
    gid_t gid = 10123;
    present_owner_as_root(&uid, &gid);
    ASSERT_TRUE(uid == 0 && gid == 0, "the app's user and group are root's");
    uid = 1000;
    gid = 20123;
    present_owner_as_root(&uid, &gid);
    ASSERT_TRUE(uid == 1000 && gid == 20123, "other users and groups stay (the app's cache group too)");
    uid = 10123;
    present_owner_as_root(&uid, NULL);
    ASSERT_TRUE(uid == 0, "the user alone, as statx asks for it");

    struct stat st;
    memset(&st, 0, sizeof(st));
    st.st_uid = 10123;
    st.st_gid = 9997;
    apply_stat_emulation(&st);
    ASSERT_TRUE(st.st_uid == 0 && st.st_gid == 9997, "a stat() result: the app's files are root's");

    // A real file through the stat hook, with the ids of whoever runs the test as the app's
    g_app_uid = (uid_t)-1;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/cortex_owner_XXXXXX", get_test_tmp_dir());
    int fd = mkstemp(path);
    ASSERT_TRUE(fd >= 0, "a file");
    close(fd);
    memset(&st, 0, sizeof(st));
    ASSERT_EQ(hook_stat(path, &st), 0, "stat");
    ASSERT_TRUE(st.st_uid == 0 && st.st_gid == 0, "a file the tests made is root's");
    unlink(path);

    g_app_uid = saved_uid;
    g_app_gid = saved_gid;
}

// The ids of other users (ids.c): the rules of the kernel for who may change to what, as perl's
// "$< = $> = $uid ... $> = 0" in pg_createcluster uses them, and the owners chown() records
static void test_ids_and_owners(void) {
    cortex_ids_t saved = g_ids;
    int saved_loaded = g_ids_loaded;
    __atomic_store_n(&g_ids_loaded, 1, __ATOMIC_RELEASE);

    cortex_ids_t p;
    char buf[256];
    ASSERT_EQ(ids_parse("1,2,3:4,5,6:7,8", &p), 0, "ids parse");
    ASSERT_TRUE(p.r == 1 && p.e == 2 && p.s == 3 && p.gr == 4 && p.ge == 5 && p.gs == 6 && p.ngroups == 2 && p.groups[1] == 8, "every field");
    ASSERT_TRUE(ids_format(&p, buf, sizeof(buf)) > 0 && strcmp(buf, "1,2,3:4,5,6:7,8") == 0, "and back");
    ASSERT_TRUE(ids_parse("1,2:3,4,5", &p) != 0 && ids_parse("a,b,c:1,2,3", &p) != 0 && ids_parse("", &p) != 0, "malformed values are refused");

    memset(&g_ids, 0, sizeof(g_ids));
    ASSERT_EQ(ids_setre(0, 1000, (unsigned long)(uid_t)-1), 0, "root sets its real id");
    ASSERT_TRUE(g_ids.r == 1000 && g_ids.e == 0 && g_ids.s == 0, "the saved id stays root's");
    ASSERT_EQ(ids_setre(0, (unsigned long)(uid_t)-1, 1000), 0, "and its effective one");
    ASSERT_TRUE(g_ids.e == 1000 && g_ids.s == 0, "to the real one: the saved id is kept");
    ASSERT_EQ(ids_setres(0, (unsigned long)-1, 0, (unsigned long)-1), 0, "root comes back through the saved id");
    ASSERT_TRUE(g_ids.e == 0, "euid 0 again");

    ASSERT_EQ(ids_setuid(0, 1000), 0, "setuid() as root");
    ASSERT_TRUE(g_ids.r == 1000 && g_ids.e == 1000 && g_ids.s == 1000, "sets all three");
    errno = 0;
    ASSERT_TRUE(ids_setuid(0, 0) == -1 && errno == EPERM, "and there is no way back");
    errno = 0;
    ASSERT_TRUE(ids_setres(0, 5, 5, 5) == -1 && errno == EPERM, "nor to another user");
    gid_t one = 7;
    errno = 0;
    ASSERT_TRUE(ids_setgroups(1, &one) == -1 && errno == EPERM, "only root sets the groups");

    // A vfork() child uses this process's memory: what it changes is its own, as with the kernel's ids
    memset(&g_ids, 0, sizeof(g_ids));
    g_ids_pid = getpid();
    int vst = -1;
    pid_t vp = vfork();
    if (vp == 0) {
        gid_t two[2] = {1000, 27};
        int ok = ids_setgroups(2, two) == 0 && ids_setuid(1, 1000) == 0 && ids_setuid(0, 1000) == 0;
        const cortex_ids_t *c = ids_now();
        ok = ok && c->r == 1000 && c->e == 1000 && c->s == 1000 && c->ge == 1000 && c->ngroups == 2 && ids_setuid(0, 0) == -1;
        _exit(ok ? 0 : 1);
    }
    waitpid(vp, &vst, 0);
    ASSERT_EQ(vst, 0, "a vfork() child becomes another user");
    ASSERT_TRUE(ids_now()->e == 0 && ids_now()->ge == 0 && ids_now()->ngroups == 0, "and its parent stays root");
    fflush(NULL);
    vp = fork();
    if (vp == 0) {
        // a child without ids_after_fork() (_Fork, clone): the process's ids, then its own
        int ok = ids_now()->e == 0 && ids_setuid(0, 33) == 0 && ids_now()->e == 33;
        ids_after_fork();
        ok = ok && g_ids.e == 33 && g_ids_child_pid == 0 && g_ids_pid == getpid() && ids_setuid(0, 0) == -1;
        _exit(ok ? 0 : 1);
    }
    waitpid(vp, &vst, 0);
    ASSERT_EQ(vst, 0, "a child has its parent's ids until it changes them");
    ASSERT_EQ(ids_setuid(0, 1000), 0, "the parent changes its own");
    ASSERT_EQ(g_ids.e, 1000, "where they are");
    __atomic_store_n(&g_ids_child_pid, 0, __ATOMIC_RELEASE);
    g_ids_pid = 0;

    // The ids a program is started with
    memset(&g_ids, 0, sizeof(g_ids));
    char *env = ids_env_for_exec(NULL, NULL);
    ASSERT_TRUE(env == NULL, "root's are the default: no variable");
    g_ids.r = g_ids.e = g_ids.s = 26;
    env = ids_env_for_exec(NULL, NULL);
    ASSERT_TRUE(env && strcmp(env, "CORTEX_IDS=26,26,26:0,0,0") == 0, "another user's are passed on");
    free(env);
    ASSERT_TRUE(ids_env_for_exec(NULL, "root") == NULL, "CORTEX_BECOME=root makes it root");

    // A recorded owner
    char root[PATH_MAX], file[PATH_MAX];
    snprintf(root, sizeof(root), "%s/cortex_owners_%d", get_test_tmp_dir(), getpid());
    rm_rf(root);
    mkdir(root, 0755);
    char saved_root[PATH_MAX];
    size_t saved_len = g_cortex_root_len;
    memcpy(saved_root, g_cortex_root, saved_len);
    saved_root[saved_len] = '\0';
    cortex_set_root(root, strlen(root));
    snprintf(file, sizeof(file), "%s/f", root);
    int fd = open(file, O_CREAT | O_WRONLY, 0644);
    close(fd);
    memset(&g_ids, 0, sizeof(g_ids));
    ASSERT_EQ(fake_chown(AT_FDCWD, file, 26, 27, 0), 0, "root gives a file away");
    struct stat st;
    ASSERT_EQ(stat(file, &st), 0, "stat");
    uid_t u = st.st_uid;
    gid_t g = st.st_gid;
    present_owner(&u, &g, (uint64_t)st.st_dev, (uint64_t)st.st_ino);
    ASSERT_TRUE(u == 26 && g == 27, "the new owner is seen");
    uint64_t d = 0, i = 0;
    ASSERT_TRUE(ow_key_at(AT_FDCWD, file, &d, &i), "the name has a record");
    ow_forget(d, i);
    u = st.st_uid;
    g = st.st_gid;
    present_owner(&u, &g, (uint64_t)st.st_dev, (uint64_t)st.st_ino);
    ASSERT_TRUE(u == 0 && g == 0, "removed with the file: root's again");
    ASSERT_EQ(fake_chown(AT_FDCWD, file, 0, 0, 0), 0, "a chown to root records nothing");
    ASSERT_TRUE(!ow_key_at(AT_FDCWD, file, &d, &i), "no record");

    /* Files under $CORTEX_ROOT/home default to 1000:1000 (cortex:cortex) without filling owners,
     * while explicit chown to 0:0 inside home persists and chown 1000:1000 clears the entry. */
    char home_dir[PATH_MAX], home_file[PATH_MAX];
    snprintf(home_dir, sizeof(home_dir), "%s/home", root);
    mkdir(home_dir, 0755);
    snprintf(home_file, sizeof(home_file), "%s/userfile", home_dir);
    fd = open(home_file, O_CREAT | O_WRONLY, 0644);
    close(fd);
    ASSERT_EQ(stat(home_file, &st), 0, "stat home file");
    u = st.st_uid;
    g = st.st_gid;
    present_owner_ex(&u, &g, (uint64_t)st.st_dev, (uint64_t)st.st_ino, 1000, 1000);
    ASSERT_TRUE(u == 1000 && g == 1000, "home file defaults to cortex (1000:1000)");
    g_ids.r = g_ids.e = g_ids.s = 1000;
    g_ids.gr = g_ids.ge = g_ids.gs = 1000;
    ow_record_new_at(AT_FDCWD, home_file, AT_SYMLINK_NOFOLLOW);
    ASSERT_TRUE(!ow_key_at(AT_FDCWD, home_file, &d, &i), "new home file created as cortex takes no owner slot");
    memset(&g_ids, 0, sizeof(g_ids));
    ASSERT_EQ(fake_chown(AT_FDCWD, home_file, 0, 0, 0), 0, "root chown inside home succeeds");
    ASSERT_TRUE(ow_key_at(AT_FDCWD, home_file, &d, &i), "root owner inside home is explicitly recorded");
    u = st.st_uid;
    g = st.st_gid;
    present_owner_ex(&u, &g, (uint64_t)st.st_dev, (uint64_t)st.st_ino, 1000, 1000);
    ASSERT_TRUE(u == 0 && g == 0, "explicit root owner inside home overrides default");
    ASSERT_EQ(fake_chown(AT_FDCWD, home_file, 1000, 1000, 0), 0, "chown back to 1000:1000 succeeds");
    ASSERT_TRUE(!ow_key_at(AT_FDCWD, home_file, &d, &i), "chown back to home default clears owner record");

    cortex_set_root(saved_root, saved_len);
    rm_rf(root);
    g_ids = saved;
    __atomic_store_n(&g_ids_loaded, saved_loaded, __ATOMIC_RELEASE);
}

static void test_listening_port_report(void) {
    const char *tmp = get_test_tmp_dir();
    char root[PATH_MAX], dir[PATH_MAX], file[PATH_MAX];
    snprintf(root, sizeof(root), "%s/cortex_listen_%d", tmp, getpid());
    rm_rf(root);
    snprintf(dir, sizeof(dir), "%s/run/cortex/listening", root);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(fd >= 0, "a TCP socket");
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(bind(fd, (struct sockaddr *)&sin, sizeof(sin)), 0, "bound to a free port");
    ASSERT_EQ(listen(fd, 4), 0, "listening");
    socklen_t len = sizeof(sin);
    getsockname(fd, (struct sockaddr *)&sin, &len);
    int port = ntohs(sin.sin_port);
    ASSERT_EQ(listening_tcp_port(fd), port, "the port of a listening socket");

    snprintf(file, sizeof(file), "%s/%d", dir, port);
    report_listening_port(root, strlen(root), port, "node");
    ASSERT_TRUE(access(file, F_OK) != 0, "nothing without the app's directory");

    char cmd[PATH_MAX + 16];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", dir);
    ASSERT_EQ(system(cmd), 0, "the app's directory");
    report_listening_port(root, strlen(root), port, "node");
    char expected[64], got[64] = "";
    snprintf(expected, sizeof(expected), "%d node\n", (int)getpid());
    FILE *f = fopen(file, "r");
    ASSERT_TRUE(f != NULL, "the port is reported");
    if (f) {
        size_t n = fread(got, 1, sizeof(got) - 1, f);
        got[n] = '\0';
        fclose(f);
    }
    ASSERT_STR_EQ(got, expected, "with the process and its name");
    report_listening_port(root, strlen(root), 0, "x");
    report_listening_port(root, 0, port + 1, "x");
    ASSERT_TRUE(access(dir, F_OK) == 0, "no report for port 0 or without a rootfs");

    /* only a port the program chose below the kernel's own range is reported (#51) */
    ASSERT_EQ(ephemeral_port_low("32768\t60999\n"), 32768, "Linux's range");
    ASSERT_EQ(ephemeral_port_low(" 37000 50000"), 37000, "a range of its own");
    ASSERT_EQ(ephemeral_port_low(NULL), 32768, "no file: Linux's default");
    ASSERT_EQ(ephemeral_port_low("x"), 32768, "nonsense: Linux's default");
    ASSERT_EQ(ephemeral_port_low("0 1"), 32768, "port 0 is no range");
    ASSERT_TRUE(listening_port_is_reported(1, 3000, 32768), "npm run dev on 3000");
    ASSERT_TRUE(listening_port_is_reported(1, 32767, 32768), "the last port below the range");
    ASSERT_TRUE(!listening_port_is_reported(0, 3000, 32768), "a port the kernel picked");
    ASSERT_TRUE(!listening_port_is_reported(1, 44445, 32768), "a chosen port in the kernel's range");
    ASSERT_TRUE(!listening_port_is_reported(1, 0, 32768), "no port");
    set_chosen_port_fd(5, 1);
    set_chosen_port_fd(6, 0);
    ASSERT_TRUE(is_chosen_port_fd(5) && !is_chosen_port_fd(6), "a chosen port is kept per descriptor");
    set_chosen_port_fd(5, 0);
    ASSERT_TRUE(!is_chosen_port_fd(5), "and forgotten");
    set_chosen_port_fd(CORTEX_CHOSEN_PORT_FDS + 3, 1);
    ASSERT_TRUE(!is_chosen_port_fd(CORTEX_CHOSEN_PORT_FDS + 3) && !is_chosen_port_fd(-1), "descriptors past the bitmap are not chosen");

    int udp = socket(AF_INET, SOCK_DGRAM, 0);
    ASSERT_EQ(listening_tcp_port(-1), 0, "no port for a bad descriptor");
    int unix_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    ASSERT_EQ(listening_tcp_port(unix_fd), 0, "no port for a Unix socket");
    close(udp);
    close(unix_fd);
    close(fd);
    rm_rf(root);
}

static void test_dns_helpers(void) {
    cortex_dns_server_t s;
    ASSERT_EQ(dns_server_from_string("8.8.8.8", &s), 1, "IPv4 server");
    ASSERT_EQ(s.addr.ss_family, AF_INET, "IPv4 family");
    ASSERT_EQ(ntohs(((struct sockaddr_in *)&s.addr)->sin_port), 53, "port 53");
    ASSERT_EQ(dns_server_from_string("2001:4860:4860::8888", &s), 1, "IPv6 server");
    ASSERT_EQ(s.addr.ss_family, AF_INET6, "IPv6 family");
    ASSERT_EQ(s.len, sizeof(struct sockaddr_in6), "IPv6 length");
    cortex_dns_server_t java_form;
    ASSERT_EQ(dns_server_from_string("2001:4860:4860:0:0:0:0:8888", &java_form), 1, "Java's uncompressed IPv6 form");
    ASSERT_EQ(dns_server_equal(&s, &java_form), 1, "both spellings are the same server");
    ASSERT_EQ(dns_server_from_string("127.0.0.53", &s), 0, "IPv4 loopback is skipped");
    ASSERT_EQ(dns_server_from_string("0.0.0.0", &s), 0, "unspecified IPv4 is skipped");
    ASSERT_EQ(dns_server_from_string("::1", &s), 0, "IPv6 loopback is skipped");
    ASSERT_EQ(dns_server_from_string("::", &s), 0, "unspecified IPv6 is skipped");
    ASSERT_EQ(dns_server_from_string("::ffff:127.0.0.1", &s), 0, "IPv4-mapped loopback is skipped");
    ASSERT_EQ(dns_server_from_string("fe80::1", &s), 0, "link-local without a scope is skipped");
    ASSERT_EQ(dns_server_from_string("fe80::1%7", &s), 1, "link-local with a numeric scope");
    ASSERT_EQ(((struct sockaddr_in6 *)&s.addr)->sin6_scope_id, 7, "scope id kept");
    ASSERT_EQ(dns_server_from_string("dns.google", &s), 0, "names are not addresses");

    cortex_dns_server_t list[3];
    const char *conf =
        "# written by Cortex\n"
        "nameserver 127.0.0.53\n"
        "nameserver\t2001:4860:4860::8844 # comment\n"
        "options timeout:1 attempts:2 rotate\n"
        "  nameserver 1.1.1.1\r\n"
        "nameservers 9.9.9.9\n"
        "nameserver 8.8.8.8\n"
        "nameserver 8.8.4.4\n";
    ASSERT_EQ(parse_nameservers(conf, list, 3), 3, "three usable servers, at most three");
    ASSERT_EQ(list[0].addr.ss_family, AF_INET6, "the IPv6 server first, loopback skipped");
    ASSERT_EQ(list[1].addr.ss_family, AF_INET, "then 1.1.1.1 (leading spaces, CRLF)");
    ASSERT_EQ(((struct sockaddr_in *)&list[2].addr)->sin_addr.s_addr, inet_addr("8.8.8.8"), "\"nameservers\" is not a nameserver line");
    ASSERT_EQ(parse_nameservers("", list, 3), 0, "an empty file has none");

    unsigned char q[512];
    int qlen = dns_build_query("example.com", CORTEX_DNS_TYPE_AAAA, 0xbeef, q, sizeof(q));
    static const unsigned char expected[] = {
        0xbe, 0xef, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0x00, 28, 0x00, 0x01,
    };
    ASSERT_EQ(qlen, (int)sizeof(expected), "query length");
    ASSERT_EQ(memcmp(q, expected, sizeof(expected)), 0, "query bytes");
    ASSERT_EQ(dns_build_query("example.com.", CORTEX_DNS_TYPE_AAAA, 0xbeef, q, sizeof(q)), (int)sizeof(expected), "a trailing dot is the same name");
    ASSERT_EQ(dns_build_query("a..b", CORTEX_DNS_TYPE_A, 1, q, sizeof(q)), -1, "empty label");
    ASSERT_EQ(dns_build_query("", CORTEX_DNS_TYPE_A, 1, q, sizeof(q)), -1, "empty name");
    char long_label[80];
    memset(long_label, 'a', 64);
    strcpy(long_label + 64, ".com");
    ASSERT_EQ(dns_build_query(long_label, CORTEX_DNS_TYPE_A, 1, q, sizeof(q)), -1, "label over 63 bytes");

    // Reply: www.example.com is a CNAME of edge.example.net, which has the AAAA 2001:db8::1
    unsigned char r[512];
    int n = 0;
    static const unsigned char head[] = { 0xbe, 0xef, 0x81, 0x80, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00 };
    memcpy(r, head, sizeof(head)); n = sizeof(head);
    static const unsigned char question[] = { 3, 'w', 'w', 'w', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0, 28, 0, 1 };
    memcpy(r + n, question, sizeof(question)); n += sizeof(question);
    // answer 1: name -> question (offset 12), CNAME, rdata "edge" + "example" label + "net"
    static const unsigned char cname[] = {
        0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 18,
        4, 'e', 'd', 'g', 'e', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'n', 'e', 't', 0,
    };
    int cname_rdata = n + 12;
    memcpy(r + n, cname, sizeof(cname)); n += sizeof(cname);
    // answer 2: name "edge" + pointer to "example.net" inside the CNAME rdata (labels, then a pointer)
    unsigned char aaaa[] = { 4, 'e', 'd', 'g', 'e', 0xc0, 0, 0, 28, 0, 1, 0, 0, 0, 60, 0, 16,
                             0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
    aaaa[6] = (unsigned char)(cname_rdata + 5);
    memcpy(r + n, aaaa, sizeof(aaaa)); n += sizeof(aaaa);

    unsigned char addr[16];
    ASSERT_EQ(dns_parse_answer(r, n, 0xbeef, CORTEX_DNS_TYPE_AAAA, addr), 0, "AAAA behind a CNAME and a compressed name");
    struct in6_addr want6;
    inet_pton(AF_INET6, "2001:db8::1", &want6);
    ASSERT_EQ(memcmp(addr, &want6, 16), 0, "the AAAA address");
    // An answer that there is no such address ends the lookup (1): other servers are not asked.
    ASSERT_EQ(dns_parse_answer(r, n, 0xbeef, CORTEX_DNS_TYPE_A, addr), 1, "no A record in it: a final answer");
    r[3] = 0x83; // NXDOMAIN
    ASSERT_EQ(dns_parse_answer(r, n, 0xbeef, CORTEX_DNS_TYPE_AAAA, addr), 1, "no such name: a final answer");
    // Worth asking another server about (-1)
    r[3] = 0x82; // SERVFAIL
    ASSERT_EQ(dns_parse_answer(r, n, 0xbeef, CORTEX_DNS_TYPE_AAAA, addr), -1, "a server failure");
    r[3] = 0x80;
    ASSERT_EQ(dns_parse_answer(r, n, 0xbeee, CORTEX_DNS_TYPE_AAAA, addr), -1, "a reply to another query");
    ASSERT_EQ(dns_parse_answer(r, n - 4, 0xbeef, CORTEX_DNS_TYPE_AAAA, addr), -1, "a cut-off reply");
    r[2] = 0x83; // truncated (TC), and no A record in what arrived
    ASSERT_EQ(dns_parse_answer(r, n, 0xbeef, CORTEX_DNS_TYPE_A, addr), -1, "a truncated reply is not a final answer");
    r[2] = 0x81;
    r[2] = 0x01; // a query, not a reply
    ASSERT_EQ(dns_parse_answer(r, n, 0xbeef, CORTEX_DNS_TYPE_AAAA, addr), -1, "not a reply");
    r[2] = 0x81;
    // a pointer loop must not hang
    unsigned char loop[] = { 0xbe, 0xef, 0x81, 0x80, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 1, 'a', 1, 'b' };
    ASSERT_EQ(dns_parse_answer(loop, (int)sizeof(loop), 0xbeef, CORTEX_DNS_TYPE_A, addr), -1, "an unterminated name");
}

/* 9d. Static programs: blocked syscall sites are patched the way the hook's SIGSYS handler answers */
static void put32(unsigned char *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put16(unsigned char *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

static void test_static_syscall_patching(void) {
    // AArch64
    static const uint32_t code[] = {
        0xd2800c68, 0xd4000001,             // mov x8, #99 (set_robust_list); svc #0      -> nop
        0xd2803668, 0xaa0203e1, 0xd4000001, // mov x8, #435 (clone3); mov x1, x2; svc     -> mov x0, #-38
        0x52801268, 0xd4000001,             // mov w8, #147 (setresuid); svc              -> x0 = 0, marked
        0xd2800808, 0xd4000001,             // mov x8, #64 (write); svc                   untouched
        0xd28024a8, 0x14000002, 0xd4000001, // mov x8, #293 (rseq); b; svc               untouched: a branch
        0xd2803668, 0xd2800808, 0xd4000001, // mov x8, #435; mov x8, #64; svc            untouched: x8 rewritten
    };
    unsigned char buf[sizeof(code)];
    for (size_t i = 0; i < sizeof(code) / 4; i++) put32(buf + i * 4, code[i]);
    ASSERT_EQ(patch_seccomp_syscalls(buf, 0, sizeof(buf), 183), 3, "three AArch64 sites");
    ASSERT_EQ(rd32(buf + 4), 0xd503201fu, "set_robust_list -> nop (as the script)");
    ASSERT_EQ(rd32(buf + 16), 0x928004a0u, "clone3 -> mov x0, #-38");
    ASSERT_EQ(rd32(buf + 24), CORTEX_ID_CALL_INSN, "setresuid (w8 form) -> x0 = 0, marked for the runner");
    ASSERT_EQ(rd32(buf + 32), 0xd4000001u, "write is left alone");
    ASSERT_EQ(rd32(buf + 44), 0xd4000001u, "no patch across a branch");
    ASSERT_EQ(rd32(buf + 56), 0xd4000001u, "no patch after x8 is rewritten");
    ASSERT_EQ(patch_seccomp_syscalls(buf, 0, sizeof(buf), 183), 0, "patching twice changes nothing");

    // What an older Cortex left in a program ("mov x0, #0" where setuid was) is marked for the runner, where
    // glibc's test of the result follows it; any other "mov x0, #0" stays
    static const uint32_t old[] = {
        0x2a0003e0, 0xd2801248, 0xd2800000, 0xb140041f, // mov w0, w0; mov x8, #146; mov x0, #0; cmn x0, #1, lsl #12
        0x52801268, 0xd2800000, 0xb13ffc1f,             // mov w8, #147; mov x0, #0; cmn x0, #0xfff
        0xd2801248, 0xd2800000, 0xd65f03c0,             // mov x8, #146; mov x0, #0; ret
        0xd2800c88, 0xd2800000, 0xb140041f,             // mov x8, #100 (get_robust_list): not an id's
    };
    unsigned char ob[sizeof(old)];
    for (size_t i = 0; i < sizeof(old) / 4; i++) put32(ob + i * 4, old[i]);
    ASSERT_EQ(a64_mark_id_calls(ob, 0, sizeof(ob), sizeof(ob)), 2, "two calls of an older Cortex are marked");
    ASSERT_EQ(rd32(ob + 8), CORTEX_ID_CALL_INSN, "setuid");
    ASSERT_EQ(rd32(ob + 20), CORTEX_ID_CALL_INSN, "setresuid");
    ASSERT_EQ(rd32(ob + 32), 0xd2800000u, "a constant 0 of the program's own stays");
    ASSERT_EQ(rd32(ob + 44), 0xd2800000u, "and so does another call's");

    unsigned char far[4 * 19];
    put32(far, 0xd2803668);
    for (int i = 1; i < 18; i++) put32(far + i * 4, 0xd503201f); // 17 nops
    put32(far + 18 * 4, 0xd4000001);
    ASSERT_EQ(patch_seccomp_syscalls(far, 0, sizeof(far), 183), 0, "an svc beyond 16 instructions is not the call");
    ASSERT_EQ(patch_seccomp_syscalls(buf, 0, sizeof(buf), 62 /* x86-64 */), 0, "other machines are left alone");

    // 32-bit ARM, the script's patterns
    unsigned char arm[16];
    put32(arm, 0xe30071b3); put32(arm + 4, 0xef000000); put32(arm + 8, 0xe1a00000); put32(arm + 12, 0xe1a00000);
    ASSERT_EQ(patch_seccomp_syscalls(arm, 0, sizeof(arm), 40), 1, "ARM clone3");
    ASSERT_EQ(rd32(arm + 4), 0xe3e00025u, "ARM svc -> mvn r0, #37");
    unsigned char th[24];
    put16(th, 0xf240); put16(th + 2, 0x1752); put16(th + 4, 0x2000); put16(th + 6, 0xdf00); // movw r7, #338; movs r0, #0; svc
    put16(th + 8, 0xf240); put16(th + 10, 0x17b3); put16(th + 12, 0xdf00);               // movw r7, #435; svc
    for (int i = 14; i < 24; i += 2) put16(th + i, 0xbf00);
    ASSERT_EQ(patch_seccomp_syscalls(th, 0, sizeof(th), 40), 2, "two Thumb sites");
    ASSERT_EQ(rd16(th + 6), 0xbf00, "Thumb set_robust_list svc -> nop");
    ASSERT_EQ(rd16(th + 0), 0xf240, "and its movw stays");
    ASSERT_EQ(rd16(th + 8), 0xf06f, "Thumb clone3 movw -> mvn.w r0, #37");
    ASSERT_EQ(rd16(th + 10), 0x0025, "(second half)");
    ASSERT_EQ(rd16(th + 12), 0xbf00, "and its svc -> nop");

    // A whole static AArch64 program on disk
    const char *tmp = get_test_tmp_dir();
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/cortex_static_%d", tmp, getpid());
    unsigned char elf[0x1000 + sizeof(code)];
    memset(elf, 0, sizeof(elf));
    memcpy(elf, "\x7f" "ELF", 4);
    elf[4] = 2; elf[5] = 1; elf[6] = 1;
    put16(elf + 16, 2); put16(elf + 18, 183);                 // ET_EXEC, EM_AARCH64
    put32(elf + 32, 64);                                      // e_phoff
    put16(elf + 52, 64); put16(elf + 54, 56); put16(elf + 56, 1);
    unsigned char *ph = elf + 64;
    put32(ph, 1); put32(ph + 4, 5);                           // PT_LOAD, R+X
    put32(ph + 8, 0x1000);                                    // p_offset
    put32(ph + 32, sizeof(code)); put32(ph + 40, sizeof(code)); // p_filesz, p_memsz
    for (size_t i = 0; i < sizeof(code) / 4; i++) put32(elf + 0x1000 + i * 4, code[i]);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0755);
    ASSERT_TRUE(fd >= 0, "create static program");
    ASSERT_EQ(write(fd, elf, sizeof(elf)), (ssize_t)sizeof(elf), "write static program");
    close(fd);
    struct timespec old_times[2] = { { 1500000000, 0 }, { 1500000000, 0 } };
    utimensat(AT_FDCWD, path, old_times, 0);
    ASSERT_EQ(chmod(path, 0555), 0, "make it read-only");

    ASSERT_EQ(prepare_static_program(path), 3, "three sites patched in the file");
    unsigned char back[sizeof(elf)];
    fd = open(path, O_RDONLY);
    ASSERT_EQ(read(fd, back, sizeof(back)), (ssize_t)sizeof(back), "read it back");
    close(fd);
    ASSERT_EQ(rd32(back + 0x1000 + 16), 0x928004a0u, "clone3 patched on disk");
    ASSERT_EQ(memcmp(back, elf, 0x1000), 0, "headers untouched");
    struct stat st;
    ASSERT_EQ(stat(path, &st), 0, "stat");
    ASSERT_EQ(st.st_mtime, 1500000000, "modification time kept");
    ASSERT_EQ(st.st_mode & 07777, 0555, "mode restored after making it writable");
    ASSERT_EQ(prepare_static_program(path), 0, "the second start has nothing to do");

    // A Go program (build-ID note) is left alone
    put16(elf + 56, 2);
    unsigned char *note_ph = elf + 64 + 56;
    put32(note_ph, 4); put32(note_ph + 4, 4);                 // PT_NOTE
    put32(note_ph + 8, 0x200); put32(note_ph + 32, 16);
    put32(elf + 0x200, 4); put32(elf + 0x204, 0); put32(elf + 0x208, 4); memcpy(elf + 0x20c, "Go\0\0", 4);
    chmod(path, 0755);
    fd = open(path, O_WRONLY | O_TRUNC);
    ASSERT_TRUE(fd >= 0, "rewrite as a Go program");
    ASSERT_EQ(write(fd, elf, sizeof(elf)), (ssize_t)sizeof(elf), "write Go program");
    close(fd);
    ASSERT_EQ(prepare_static_program(path), 0, "Go programs are not patched");
    fd = open(path, O_RDONLY);
    ASSERT_EQ(read(fd, back, sizeof(back)), (ssize_t)sizeof(back), "read Go program back");
    close(fd);
    ASSERT_EQ(rd32(back + 0x1000 + 16), 0xd4000001u, "its code is untouched");
    unlink(path);
    ASSERT_EQ(prepare_static_program(path), -1, "a missing file is reported");

    // Where a static program starts others (#99): "mov x8, #221|#281" ... "svc #0"
    static const uint32_t ex[] = {
        0xd2801ba8, 0xaa0203e1, 0xd4000001, // mov x8, #221; mov x1, x2; svc     -> execve
        0x52802328, 0xd4000001,             // mov w8, #281; svc                 -> execveat
        0xd2801ba8, 0x90000001, 0xd4000001, // mov x8, #221; adrp x1, 0; svc     refused: adrp moves badly
        0xd2801ba8, 0xaa1003e1, 0xd4000001, // mov x8, #221; mov x1, x16; svc    refused: x16 is the branch's
        0xd2800808, 0xd4000001,             // mov x8, #64; svc                  not an exec
    };
    unsigned char exb[sizeof(ex)];
    for (size_t i = 0; i < sizeof(ex) / 4; i++) put32(exb + i * 4, ex[i]);
    struct cortex_exec_site found[4];
    uint32_t nfound = 0;
    ASSERT_EQ(cxs_find_exec_sites(exb, 0, sizeof(exb), sizeof(exb), 0x1000, 0x1000, 0x400000, found, &nfound, 4), 2,
              "two exec calls found");
    ASSERT_EQ(nfound, 2, "both kept");
    ASSERT_EQ(found[0].mov_va, 0x400000u, "execve's mov at its address");
    ASSERT_EQ(found[0].svc_va, 0x400008u, "and its svc");
    ASSERT_EQ(found[0].nr, 221, "execve");
    ASSERT_EQ(found[1].mov_va, 0x40000cu, "execveat's mov");
    ASSERT_EQ(found[1].nr, 281, "execveat");
    nfound = 0;
    ASSERT_EQ(cxs_find_exec_sites(exb, 0, sizeof(exb), sizeof(exb), 0, 0, 0, found, &nfound, 1), 2,
              "found calls are counted when there is no room left");
    ASSERT_EQ(nfound, 1, "only what fits is kept");
    nfound = 0;
    ASSERT_EQ(cxs_find_exec_sites(exb, 0, 8, 8, 0, 0, 0, found, &nfound, 4), 0, "an svc past the end read is not looked at");

    // A call across two pieces of the file (it is read 8 MB at a time): mov at the end of one, svc in the next
    {
        size_t text = CORTEX_STATIC_CHUNK + 4096;
        size_t at = 0x1000 + CORTEX_STATIC_CHUNK - 4; // the mov of clone3: the last word of the first piece
        unsigned char *big = (unsigned char *)calloc(1, 0x1000 + text);
        ASSERT_TRUE(big != NULL, "memory for a large program");
        memcpy(big, elf, 64);
        put16(big + 56, 1);
        unsigned char *bph = big + 64;
        memset(bph, 0, 56);
        put32(bph, 1); put32(bph + 4, 5); put32(bph + 8, 0x1000);
        put32(bph + 32, (uint32_t)text); put32(bph + 40, (uint32_t)text);
        put32(big + at, 0xd2803668);      // mov x8, #435 (clone3)
        put32(big + at + 4, 0xd503201f);  // nop
        put32(big + at + 8, 0xd4000001);  // svc
        put32(big + at + 12, 0xd2801ba8); // mov x8, #221 (execve)
        put32(big + at + 16, 0xd4000001); // svc
        chmod(path, 0755);
        fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0755);
        ASSERT_TRUE(fd >= 0, "create the large program");
        ASSERT_EQ(write(fd, big, 0x1000 + text), (ssize_t)(0x1000 + text), "write it");
        close(fd);
        ASSERT_EQ(prepare_static_program(path), 1, "the call across the pieces is patched");
        unsigned char word[4];
        fd = open(path, O_RDONLY);
        ASSERT_EQ(pread(fd, word, 4, (off_t)(at + 8)), 4, "read its svc back");
        ASSERT_EQ(rd32(word), 0x928004a0u, "clone3 -> mov x0, #-38");
        struct cortex_exec_sites sites;
        ssize_t xl = fgetxattr(fd, CORTEX_EXEC_SITES_XATTR, &sites, sizeof(sites));
        if (xl < 0 && (errno == ENOTSUP || errno == EOPNOTSUPP)) {
            printf("  (no extended attributes in %s: the exec sites are not checked)\n", tmp);
        } else {
            ASSERT_EQ(xl, (ssize_t)(CORTEX_EXEC_SITES_HEAD + sizeof(struct cortex_exec_site)), "one exec site kept");
            ASSERT_EQ(sites.magic, CORTEX_EXEC_SITES_MAGIC, "with its mark");
            ASSERT_EQ(sites.site[0].mov_va, (uint64_t)(at + 12 - 0x1000), "the execve's mov, as the program sees it");
            ASSERT_EQ(sites.site[0].nr, 221, "an execve");
            struct stat bst;
            fstat(fd, &bst);
            ASSERT_EQ(sites.size, (int64_t)bst.st_size, "the file's size with it");
        }
        close(fd);
        free(big);
        unlink(path);
    }
}

/* 9. Relative exec paths ("./script.sh") must be routed like absolute ones */
static void test_absolutize_exec_path(void) {
    char tmp_root[PATH_MAX];
    snprintf(tmp_root, sizeof(tmp_root), "%s/cortex_abs_test_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(tmp_root) != NULL, "mkdtemp abs root");

    char old_cwd[PATH_MAX];
    ASSERT_TRUE(getcwd(old_cwd, sizeof(old_cwd)) != NULL, "save cwd");
    ASSERT_EQ(chdir(tmp_root), 0, "chdir into temp root");
    char cwd[PATH_MAX];
    ASSERT_TRUE(getcwd(cwd, sizeof(cwd)) != NULL, "read cwd");

    char buf[PATH_MAX], expect[PATH_MAX];
    snprintf(expect, sizeof(expect), "%s/script.sh", cwd);
    ASSERT_STR_EQ(absolutize_exec_path("./script.sh", buf, sizeof(buf)), expect, "./script.sh -> cwd/script.sh");
    ASSERT_STR_EQ(absolutize_exec_path("script.sh", buf, sizeof(buf)), expect, "bare name -> cwd/name");
    ASSERT_STR_EQ(absolutize_exec_path(".//script.sh", buf, sizeof(buf)), expect, "repeated slashes after ./ collapse");

    snprintf(expect, sizeof(expect), "%s/bin/tool", cwd);
    ASSERT_STR_EQ(absolutize_exec_path("bin/tool", buf, sizeof(buf)), expect, "sub/path -> cwd/sub/path");
    snprintf(expect, sizeof(expect), "%s/../x.sh", cwd);
    ASSERT_STR_EQ(absolutize_exec_path("../x.sh", buf, sizeof(buf)), expect, "../x.sh keeps the ..");

    const char *abs_in = "/usr/bin/env";
    ASSERT_TRUE(absolutize_exec_path(abs_in, buf, sizeof(buf)) == abs_in, "absolute paths are returned untouched");
    ASSERT_TRUE(absolutize_exec_path(NULL, buf, sizeof(buf)) == NULL, "NULL stays NULL");

    char tiny[8];
    ASSERT_STR_EQ(absolutize_exec_path("script.sh", tiny, sizeof(tiny)), "script.sh",
                  "a result that does not fit is not truncated");

    ASSERT_EQ(chdir(old_cwd), 0, "restore cwd");
    rm_rf(tmp_root);
}

/* rewrite_path() as it was before the fast path (v1.26.29), kept to prove that the rewrite gives
 * the same result for every path, rootfs prefix and buffer size. */
static int ref_is_path_prefix(const char *path, const char *prefix, size_t prefix_len) {
    if (strncmp(path, prefix, prefix_len) != 0) return 0;
    return path[prefix_len] == '/' || path[prefix_len] == '\0';
}

static const char *ref_rewrite_path(const char *root, const char *path, char *buffer, size_t bufsize) {
    if (!path) return NULL;
    if (path[0] != '/') return path;
    if (root[0] == '\0') return path;
    while (path[0] == '/' && path[1] == '/') path++;
    while (path[0] == '/' && path[1] == '.' && (path[2] == '/' || path[2] == '\0')) {
        if (path[2] == '/') {
            path += 2;
        } else {
            path = "/";
            break;
        }
    }
    if (strcmp(path, "/") == 0) {
        if (snprintf(buffer, bufsize, "%s", root) >= (int)bufsize) return cortex_too_long_path();
        return buffer;
    }
    size_t root_len = strlen(root);
    if (strncmp(path, root, root_len) == 0 && (path[root_len] == '/' || path[root_len] == '\0')) {
        return path;
    }
    /* 1.29.2: the rootfs spelled the other way (/data/data/PKG <-> /data/user/0/PKG) is the rootfs */
    char alias[PATH_MAX];
    alias[0] = '\0';
    if (strncmp(root, "/data/user/0/", 13) == 0) snprintf(alias, sizeof(alias), "/data/data/%s", root + 13);
    else if (strncmp(root, "/data/data/", 11) == 0) snprintf(alias, sizeof(alias), "/data/user/0/%s", root + 11);
    size_t alias_len = strlen(alias);
    if (alias_len > 0 && strncmp(path, alias, alias_len) == 0 && (path[alias_len] == '/' || path[alias_len] == '\0')) {
        if (snprintf(buffer, bufsize, "%s%s", root, path + alias_len) >= (int)bufsize) return cortex_too_long_path();
        return buffer;
    }
    if (strncmp(path, "/dev/shm", 8) == 0 && (path[8] == '/' || path[8] == '\0')) {
        if (snprintf(buffer, bufsize, "%s/tmp/shm%s", root, path + 8) >= (int)bufsize) return cortex_too_long_path();
        return buffer;
    }
    if (strcmp(path, "/sbin/su") == 0 || strcmp(path, "/su") == 0 ||
        ref_is_path_prefix(path, "/proc", 5) || ref_is_path_prefix(path, "/dev", 4) ||
        ref_is_path_prefix(path, "/sys", 4) || ref_is_path_prefix(path, "/system", 7) ||
        ref_is_path_prefix(path, "/vendor", 7) || ref_is_path_prefix(path, "/apex", 5) ||
        ref_is_path_prefix(path, "/product", 8) || ref_is_path_prefix(path, "/system_ext", 11) ||
        ref_is_path_prefix(path, "/odm", 4) || ref_is_path_prefix(path, "/oem", 4) ||
        ref_is_path_prefix(path, "/linkerconfig", 13) || ref_is_path_prefix(path, "/config", 7) ||
        ref_is_path_prefix(path, "/d", 2) || ref_is_path_prefix(path, "/data", 5) ||
        ref_is_path_prefix(path, "/sdcard", 7) || ref_is_path_prefix(path, "/storage", 8)) {
        return path;
    }
    if (snprintf(buffer, bufsize, "%s%s", root, path) >= (int)bufsize) return cortex_too_long_path();
    return buffer;
}

/* Compares rewrite_path_in_root() with the reference; returns the number of differences. */
static int compare_rewrite(const char *root, const char *path, size_t bufsize, int *reported) {
    char got_buf[PATH_MAX], want_buf[PATH_MAX];
    memset(got_buf, 'G', sizeof(got_buf));
    memset(want_buf, 'W', sizeof(want_buf));
    const char *got = rewrite_path_in_root(path, got_buf, bufsize);
    const char *want;
    char climbed[PATH_MAX];
    if (path && path[0] == '/' && root[0] && path_climbs_above_root(path)) {
        /* 1.30.3: a path whose ".." go above "/" is the same path without them, and always in the
           buffer (the copy made without them is the hook's own) */
        snprintf(climbed, sizeof(climbed), "%s", path);
        normalize_path(climbed);
        want = ref_rewrite_path(root, climbed, want_buf, bufsize);
        if (want == climbed) want = strlen(climbed) >= bufsize ? cortex_too_long_path() : climbed;
    } else {
        want = ref_rewrite_path(root, path, want_buf, bufsize);
    }
    int same = (got == NULL && want == NULL) || (got && want && strcmp(got, want) == 0);
    /* the buffer must never be written past bufsize */
    if (bufsize < sizeof(got_buf) && got_buf[bufsize] != 'G') same = 0;
    if (!same && !*reported) {
        fprintf(stderr, "rewrite mismatch: root='%s' path='%s' bufsize=%zu got='%s' want='%s'\n",
                root, path ? path : "(null)", bufsize, got ? got : "(null)", want ? want : "(null)");
        *reported = 1;
    }
    return same ? 0 : 1;
}

/* 10. The path translation fast path must behave exactly like the old rewrite_path() */
static void test_rewrite_path_matches_reference(void) {
    static const char *const roots[] = {
        "/data/data/org.cortex.terminal/files/cortex",
        "/data/user/0/org.cortex.terminal/files/cortex",
        "/r",
    };
    static const char *const parts[] = {
        "", ".", "..", "proc", "dev", "shm", "d", "data", "dataX", "sdcard", "storage", "system",
        "system_ext", "systemd", "vendor", "apex", "product", "odm", "oem", "linkerconfig", "config",
        "su", "sbin", "bin", "usr", "etc", "tmp", "home", "x", "procfs", "user", "0",
        "org.cortex.terminal", "files", "cortex", "cortexX", "r",
    };
    static const char *const seps[] = { "/", "//", "/./", "/../" };
    static const size_t sizes[] = { PATH_MAX, 1, 2, 3, 8, 17, 44, 45, 46, 64 };
    const size_t nparts = sizeof(parts) / sizeof(parts[0]);
    const size_t nseps = sizeof(seps) / sizeof(seps[0]);
    const size_t nsizes = sizeof(sizes) / sizeof(sizes[0]);

    int mismatches = 0, reported = 0;
    long checked = 0;
    char path[PATH_MAX];
    for (size_t r = 0; r < sizeof(roots) / sizeof(roots[0]); r++) {
        cortex_set_root(roots[r], strlen(roots[r]));
        const char *fixed[] = {
            "/", "//", "///", "/.", "/./", "/./.", "/.//proc", "//./dev/shm", "/dev/shm", "/dev/shm/x",
            "/dev/shmx", "/sbin/su", "/sbin/sux", "/su", "/su/x", "/d", "/d/x", "/data", "/database",
            "relative/path", "", "./x", "../x", roots[r], NULL,
        };
        for (int f = 0; fixed[f] != NULL; f++) {
            for (size_t s = 0; s < nsizes; s++) {
                mismatches += compare_rewrite(roots[r], fixed[f], sizes[s], &reported);
                checked++;
            }
        }
        mismatches += compare_rewrite(roots[r], NULL, PATH_MAX, &reported);
        /* the rootfs prefix itself, with and without a component boundary */
        snprintf(path, sizeof(path), "%s/etc/passwd", roots[r]);
        mismatches += compare_rewrite(roots[r], path, PATH_MAX, &reported);
        snprintf(path, sizeof(path), "%sX/etc", roots[r]);
        mismatches += compare_rewrite(roots[r], path, PATH_MAX, &reported);
        snprintf(path, sizeof(path), "/%s", roots[r]);
        mismatches += compare_rewrite(roots[r], path, PATH_MAX, &reported);

        /* every pair of components with every separator */
        for (size_t a = 0; a < nparts; a++) {
            for (size_t b = 0; b < nparts; b++) {
                for (size_t sa = 0; sa < nseps; sa++) {
                    for (size_t sb = 0; sb < nseps; sb++) {
                        snprintf(path, sizeof(path), "%s%s%s%s", seps[sa], parts[a], seps[sb], parts[b]);
                        for (size_t s = 0; s < nsizes; s++) {
                            mismatches += compare_rewrite(roots[r], path, sizes[s], &reported);
                            checked++;
                        }
                    }
                }
            }
        }
        /* longer pseudo-random paths (fixed seed, reproducible) */
        uint32_t seed = 12345u + (uint32_t)r;
        for (int i = 0; i < 20000; i++) {
            size_t len = 0;
            int depth = 1 + (int)((seed = seed * 1103515245u + 12345u) >> 16) % 6;
            path[0] = '\0';
            for (int k = 0; k < depth; k++) {
                const char *sep = seps[((seed = seed * 1103515245u + 12345u) >> 16) % nseps];
                const char *part = parts[((seed = seed * 1103515245u + 12345u) >> 16) % nparts];
                len += (size_t)snprintf(path + len, sizeof(path) - len, "%s%s", sep, part);
            }
            size_t bs = sizes[((seed = seed * 1103515245u + 12345u) >> 16) % nsizes];
            mismatches += compare_rewrite(roots[r], path, bs, &reported);
            checked++;
        }
    }
    cortex_set_root("", 0);
    ASSERT_EQ(mismatches, 0, "rewrite_path_in_root must match the previous rewrite_path for every input");
    ASSERT_TRUE(checked > 100000, "the comparison must cover a large input set");

    const char *rel = "relative/x";
    char buf[64];
    cortex_set_root("/r", 2);
    ASSERT_TRUE(rewrite_path_in_root(rel, buf, sizeof(buf)) == rel, "relative paths are returned untouched");
    ASSERT_STR_EQ(rewrite_path_in_root("/etc/passwd", buf, sizeof(buf)), "/r/etc/passwd", "rootfs path");
    ASSERT_STR_EQ(rewrite_path_in_root("/proc/self/exe", buf, sizeof(buf)), "/proc/self/exe", "Android path");
    ASSERT_STR_EQ(rewrite_path_in_root("/dev/shm/sem.x", buf, sizeof(buf)), "/r/tmp/shm/sem.x", "/dev/shm");
    /* 1.30.3: ".." never climbs above "/" into the app's own directories */
    ASSERT_STR_EQ(rewrite_path_in_root("/..", buf, sizeof(buf)), "/r", "/.. is /");
    ASSERT_STR_EQ(rewrite_path_in_root("/../..", buf, sizeof(buf)), "/r", "/../.. is /");
    ASSERT_STR_EQ(rewrite_path_in_root("/usr/../../etc/passwd", buf, sizeof(buf)), "/r/etc/passwd", "/usr/../.. is /");
    ASSERT_STR_EQ(rewrite_path_in_root("//..//proc/self/exe", buf, sizeof(buf)), "/proc/self/exe", "an Android path after climbing");
    ASSERT_STR_EQ(rewrite_path_in_root("/usr/bin/../lib/x", buf, sizeof(buf)), "/r/usr/bin/../lib/x", "a .. that stays below / is the kernel's");
    ASSERT_STR_EQ(rewrite_path_in_root("/a..b/..c", buf, sizeof(buf)), "/r/a..b/..c", "names with dots are names");
    {
        /* 1.29.4: a rootfs path that does not fit is refused (ENAMETOOLONG), never cut short to the
           name of another file */
        char longp[PATH_MAX];
        memset(longp, 'a', sizeof(longp) - 1);
        longp[0] = '/';
        longp[sizeof(longp) - 2] = '\0'; /* fits without the rootfs prefix, not with it */
        char big[PATH_MAX];
        const char *r = rewrite_path_in_root(longp, big, sizeof(big));
        ASSERT_TRUE(r != big && strlen(r) >= PATH_MAX, "a path too long with the rootfs prefix is refused");
        int fd = open(r, O_RDONLY);
        ASSERT_TRUE(fd < 0 && errno == ENAMETOOLONG, "the kernel refuses it with ENAMETOOLONG");
        if (fd >= 0) close(fd);
    }
    cortex_set_root("", 0);
    ASSERT_TRUE(rewrite_path_in_root("/etc/passwd", buf, sizeof(buf)) != buf, "no rootfs: nothing is rewritten");
}

/* 11. Helpers of the path translation and the bin <-> usr/bin retry */
/* A session's child, started with vfork(): controlling terminal, only 0-2 open, cwd, environment,
 * default signals, and the next program when the first cannot be executed. */
static void test_spawn_in_pty(void) {
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    ASSERT_TRUE(master >= 0, "posix_openpt");
    ASSERT_EQ(grantpt(master), 0, "grantpt");
    ASSERT_EQ(unlockpt(master), 0, "unlockpt");
    char slave[64];
    ASSERT_EQ(ptsname_r(master, slave, sizeof(slave)), 0, "ptsname_r");
    int extra = dup2(2, 701); /* an app descriptor that must not reach the shell */
    ASSERT_EQ(extra, 701, "dup2 to 701");
    signal(SIGPIPE, SIG_IGN);  /* the app ignores SIGPIPE; the shell must not inherit that */

    char *const argv[] = { "sh", "-c",
        "echo TTY=$(tty); echo FDS=$(ls /proc/$$/fd | tr '\\n' ' '); echo PWD=$(pwd); echo FOO=$FOO; "
        "echo SIGPIPE=$(grep SigIgn /proc/$$/status | cut -f2)", NULL };
    char *const envp[] = { "FOO=bar", "PATH=/usr/bin:/bin", NULL };
    struct pty_spawn spawn;
    memset(&spawn, 0, sizeof(spawn));
    spawn.slave_name = slave;
    spawn.cwd = "/tmp";
    spawn.notice = "notice first\n";
    struct pty_exec missing = { "/nonexistent/cortex-shell", argv, envp, "Cortex: failed to execute missing" };
    struct pty_exec sh = { "/bin/sh", argv, envp, NULL };
    spawn.exec[0] = missing;
    spawn.exec[1] = sh;
    spawn.max_fd = 4096;

    pid_t pid = spawn_in_pty(&spawn);
    ASSERT_TRUE(pid > 0, "spawn_in_pty starts the child");
    close(extra);
    signal(SIGPIPE, SIG_DFL);

    char out[4096];
    size_t len = 0;
    for (;;) {
        ssize_t n = read(master, out + len, sizeof(out) - 1 - len);
        if (n <= 0) break; /* EIO once the child is gone */
        len += (size_t)n;
        if (len >= sizeof(out) - 1) break;
    }
    out[len] = '\0';
    int status = 0;
    ASSERT_EQ(waitpid(pid, &status, 0), pid, "waitpid");
    close(master);

    ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the shell exits with 0");
    ASSERT_TRUE(strstr(out, "notice first") != NULL, "the notice is written first");
    ASSERT_TRUE(strstr(out, "failed to execute missing (error 2)") != NULL, "a failing program is reported with its error");
    ASSERT_TRUE(strstr(out, "TTY=/dev/pts/") != NULL, "the terminal is the controlling tty of stdin");
    ASSERT_TRUE(strstr(out, "FDS=0 1 2 ") != NULL || strstr(out, "FDS=0 1 2 255 ") != NULL,
                "only 0, 1 and 2 are open (bash may add 255)");
    ASSERT_TRUE(strstr(out, "701") == NULL, "the app's descriptor 701 is closed");
    ASSERT_TRUE(strstr(out, "PWD=/tmp") != NULL, "the working directory is set");
    ASSERT_TRUE(strstr(out, "FOO=bar") != NULL, "the environment is passed");
    ASSERT_TRUE(strstr(out, "SIGPIPE=0000000000000000") != NULL, "no signal is ignored in the shell");
}

/* A program's DT_RUNPATH (Ubuntu's adb: /usr/lib/<arch>/android) reaches ld.so mapped into the rootfs:
   ld.so opens those directories itself, without the hook, and found libbase.so.0 nowhere */
static void test_runpath_reaches_ld_so(void) {
    char dir[PATH_MAX], src[PATH_MAX], runpath_exe[PATH_MAX], rpath_exe[PATH_MAX], plain_exe[PATH_MAX], cmd[PATH_MAX * 4];
    snprintf(dir, sizeof(dir), "%s/cortex_runpath_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(dir) != NULL, "temporary directory");
    snprintf(src, sizeof(src), "%s/p.c", dir);
    FILE *f = fopen(src, "w");
    ASSERT_TRUE(f != NULL, "source file");
    fputs("int main(void) { return 0; }\n", f);
    fclose(f);
    snprintf(runpath_exe, sizeof(runpath_exe), "%s/runpath", dir);
    snprintf(rpath_exe, sizeof(rpath_exe), "%s/rpath", dir);
    snprintf(plain_exe, sizeof(plain_exe), "%s/plain", dir);
    snprintf(cmd, sizeof(cmd),
             "cc -o '%s' '%s' -Wl,--enable-new-dtags,-rpath,/usr/lib/aarch64-linux-gnu/android:'$ORIGIN/../lib':/system/lib64 && "
             "cc -o '%s' '%s' -Wl,--disable-new-dtags,-rpath,/usr/lib/private && cc -o '%s' '%s'",
             runpath_exe, src, rpath_exe, src, plain_exe, src);
    if (system(cmd) != 0) {
        printf("  skip: no C compiler to build programs with a RUNPATH\n");
        return;
    }

    struct exec_probe probe;
    probe_exec_file(runpath_exe, &probe);
    ASSERT_TRUE(probe.is_dynamic, "the program is dynamic");
    ASSERT_STR_EQ(probe.runpath, "/usr/lib/aarch64-linux-gnu/android:$ORIGIN/../lib:/system/lib64", "DT_RUNPATH is read");
    probe_exec_file(rpath_exe, &probe);
    ASSERT_STR_EQ(probe.runpath, "/usr/lib/private", "DT_RPATH is read when there is no DT_RUNPATH");
    probe_exec_file(plain_exe, &probe);
    ASSERT_STR_EQ(probe.runpath, "", "a program without either has none");

    char saved[PATH_MAX];
    size_t saved_len = g_cortex_root_len;
    memcpy(saved, g_cortex_root, sizeof(saved));
    snprintf(g_cortex_root, sizeof(g_cortex_root), "%s", "/data/user/0/org.cortex.terminal/files/cortex");
    g_cortex_root_len = strlen(g_cortex_root);
    const char *r = g_cortex_root;
    char want[PATH_MAX * 2], lib_path[PATH_MAX * 6];
    char ld_env[PATH_MAX];
    snprintf(ld_env, sizeof(ld_env), "LD_LIBRARY_PATH=%s/usr/lib/aarch64-linux-gnu", r);
    char *env[] = { ld_env, NULL };

    char exe[PATH_MAX];
    snprintf(exe, sizeof(exe), "%s/usr/bin/adb", r);

    /* RUNPATH: after the caller's own directories, in its order ($ORIGIN expanded in place), before the
       rootfs defaults the shell exports too */
    build_ld_library_path(env, "/usr/lib/aarch64-linux-gnu/android:$ORIGIN/../lib:/system/lib64", 0, exe, lib_path, sizeof(lib_path));
    snprintf(want, sizeof(want), "%s/usr/lib/aarch64-linux-gnu/android:%s/usr/bin/../lib:%s/lib/aarch64-linux-gnu:%s/usr/lib/aarch64-linux-gnu:", r, r, r, r);
    ASSERT_TRUE(strncmp(lib_path, want, strlen(want)) == 0,
                "RUNPATH directories mapped into the rootfs and in order ($ORIGIN in place), before the rootfs defaults");
    ASSERT_TRUE(strstr(lib_path, "$ORIGIN") == NULL, "$ORIGIN is expanded");
    ASSERT_TRUE(strstr(lib_path, ":/system/lib64") == NULL, "a directory outside the rootfs is not added");

    char ld_env2[PATH_MAX * 2];
    snprintf(ld_env2, sizeof(ld_env2), "LD_LIBRARY_PATH=/opt/custom:%s/usr/lib/aarch64-linux-gnu", r);
    char *env2[] = { ld_env2, NULL };
    build_ld_library_path(env2, "/usr/lib/aarch64-linux-gnu/android", 0, exe, lib_path, sizeof(lib_path));
    snprintf(want, sizeof(want), "%s/opt/custom:%s/usr/lib/aarch64-linux-gnu/android:%s/lib/aarch64-linux-gnu:", r, r, r);
    ASSERT_TRUE(strncmp(lib_path, want, strlen(want)) == 0, "a directory the user added stays before a RUNPATH");

    /* RPATH: before LD_LIBRARY_PATH, as ld.so searches it */
    build_ld_library_path(env2, "/usr/lib/private", 1, exe, lib_path, sizeof(lib_path));
    snprintf(want, sizeof(want), "%s/usr/lib/private:%s/opt/custom:%s/lib/aarch64-linux-gnu:", r, r, r);
    ASSERT_TRUE(strncmp(lib_path, want, strlen(want)) == 0, "an RPATH comes before the caller's directories");

    /* A RUNPATH that names a default directory: in its place, and only once */
    build_ld_library_path(env, "/usr/lib/aarch64-linux-gnu", 0, exe, lib_path, sizeof(lib_path));
    snprintf(want, sizeof(want), "%s/usr/lib/aarch64-linux-gnu:", r);
    ASSERT_TRUE(strncmp(lib_path, want, strlen(want)) == 0 && strstr(lib_path + strlen(want), "/usr/lib/aarch64-linux-gnu:") == NULL,
                "a directory the list holds already is not added twice");

    char plain_path[PATH_MAX * 6], before[PATH_MAX * 2];
    build_ld_library_path(env, NULL, 0, exe, plain_path, sizeof(plain_path));
    snprintf(before, sizeof(before), "%s/usr/lib/aarch64-linux-gnu:%s/lib/aarch64-linux-gnu:", r, r);
    ASSERT_TRUE(strncmp(plain_path, before, strlen(before)) == 0, "without a RUNPATH the caller's list comes first, as before");
    build_ld_library_path(env, "", 0, exe, lib_path, sizeof(lib_path));
    ASSERT_STR_EQ(lib_path, plain_path, "an empty RUNPATH changes nothing");

    /* A RUNPATH longer than the probe keeps its first whole entries */
    char long_exe[PATH_MAX], long_rpath[2048];
    size_t lr = 0;
    for (int i = 0; i < 30; i++) lr += (size_t)snprintf(long_rpath + lr, sizeof(long_rpath) - lr, "%s/usr/lib/private_directory_number_%02d_xxxxxxxxxx", i ? ":" : "", i);
    snprintf(long_exe, sizeof(long_exe), "%s/long", dir);
    snprintf(cmd, sizeof(cmd), "cc -o '%s' '%s' -Wl,--enable-new-dtags,-rpath,%s", long_exe, src, long_rpath);
    if (system(cmd) == 0) {
        probe_exec_file(long_exe, &probe);
        size_t got = strlen(probe.runpath);
        ASSERT_TRUE(got > 0 && got < sizeof(probe.runpath), "a long RUNPATH is kept in part");
        ASSERT_TRUE(strncmp(probe.runpath, long_rpath, got) == 0 && (long_rpath[got] == ':' || long_rpath[got] == '\0'),
                    "and ends with a whole entry");
        unlink(long_exe);
    }

    /* Program headers and dynamic entries beyond one read: 50 headers, 200 DT_NEEDED before DT_RUNPATH */
    {
        enum { PHN = 50, NEEDED = 200 };
        size_t ph_off = 64, dyn_off = ph_off + PHN * 56, dyn_n = NEEDED + 3, str_off = dyn_off + dyn_n * 16;
        const char rp[] = "/usr/lib/aarch64-linux-gnu/android";
        size_t total = str_off + 1 + sizeof(rp);
        unsigned char *img = calloc(1, total);
        ASSERT_TRUE(img != NULL, "image");
        img[0] = 0x7f; img[1] = 'E'; img[2] = 'L'; img[3] = 'F'; img[4] = 2; img[5] = 1;
        uint64_t u64 = ph_off; memcpy(img + 32, &u64, 8);
        uint16_t u16 = 56; memcpy(img + 54, &u16, 2);
        u16 = PHN; memcpy(img + 56, &u16, 2);
        for (int i = 0; i < PHN; i++) {
            unsigned char *e = img + ph_off + (size_t)i * 56;
            uint32_t type = i == 0 ? 3 /* PT_INTERP */ : i == 1 ? 1 /* PT_LOAD */ : i == PHN - 1 ? 2 /* PT_DYNAMIC */ : 4 /* PT_NOTE */;
            memcpy(e, &type, 4);
            uint64_t off = 0, vaddr = 0, filesz = 0;
            if (type == 1) { off = 0; vaddr = 0x10000; filesz = total; }
            if (type == 2) { off = dyn_off; vaddr = 0x10000 + dyn_off; filesz = dyn_n * 16; }
            memcpy(e + 8, &off, 8); memcpy(e + 16, &vaddr, 8); memcpy(e + 32, &filesz, 8);
        }
        for (size_t i = 0; i < dyn_n; i++) {
            int64_t tag = i < NEEDED ? 1 : i == NEEDED ? 5 : i == NEEDED + 1 ? 29 : 0;
            uint64_t val = tag == 5 ? 0x10000 + str_off : tag == 29 ? 1 : 0;
            memcpy(img + dyn_off + i * 16, &tag, 8); memcpy(img + dyn_off + i * 16 + 8, &val, 8);
        }
        memcpy(img + str_off + 1, rp, sizeof(rp));
        char big[PATH_MAX];
        snprintf(big, sizeof(big), "%s/big", dir);
        int fd = open(big, O_CREAT | O_TRUNC | O_WRONLY, 0755);
        ASSERT_TRUE(fd >= 0 && write(fd, img, total) == (ssize_t)total, "image written");
        close(fd);
        free(img);
        probe_exec_file(big, &probe);
        ASSERT_STR_EQ(probe.runpath, rp, "a RUNPATH after many program headers and DT_NEEDED entries is read");
        ASSERT_EQ(probe.runpath_is_rpath, 0, "and known as a DT_RUNPATH");
        unlink(big);
    }
    probe_exec_file(rpath_exe, &probe);
    ASSERT_EQ(probe.runpath_is_rpath, 1, "a DT_RPATH is known as one");

    memcpy(g_cortex_root, saved, sizeof(saved));
    g_cortex_root_len = saved_len;
    unlink(runpath_exe); unlink(rpath_exe); unlink(plain_exe); unlink(src); rmdir(dir);
}

/* /etc/ld.so.conf and the files it includes reach ld.so as --library-path, mapped into the rootfs,
   read again when ld.so.conf, ld.so.conf.d or ld.so.cache changes; ldd's direct ld.so call finds its program */
static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (f) { fputs(text, f); fclose(f); }
}

static void test_ld_so_conf(void) {
    char root[PATH_MAX], path[PATH_MAX];
    snprintf(root, sizeof(root), "%s/cortex_ldconf_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(root) != NULL, "temporary rootfs");
    snprintf(path, sizeof(path), "%s/etc", root); mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d", root); mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf", root);
    write_text(path, "include /etc/ld.so.conf.d/*.conf\n");
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d/aarch64-linux-gnu.conf", root);
    write_text(path, "# Multiarch support\n/usr/local/lib/aarch64-linux-gnu\n/lib/aarch64-linux-gnu\n/usr/lib/aarch64-linux-gnu\n");
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d/zz-opt.conf", root);
    write_text(path, "  /opt/conflib/   # trailing comment\nhwcap 0 nosegneg\n/opt/old=libc5\ninclude extra/*.conf\n\n");
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d/extra", root); mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d/extra/a.conf", root);
    write_text(path, "/opt/extra\n");
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d/.hidden.conf", root);
    write_text(path, "/opt/hidden\n");
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d/notes.txt", root);
    write_text(path, "/opt/notes\n");

    char saved[PATH_MAX];
    size_t saved_len = g_cortex_root_len;
    memcpy(saved, g_cortex_root, sizeof(saved));
    snprintf(g_cortex_root, sizeof(g_cortex_root), "%s", root);
    g_cortex_root_len = strlen(g_cortex_root);
    g_ldconf.valid = 0;

    char conf[PATH_MAX * 2], want[PATH_MAX * 4];
    ldconf_dirs(conf, sizeof(conf));
    snprintf(want, sizeof(want), "%s/usr/local/lib/aarch64-linux-gnu:%s/lib/aarch64-linux-gnu:%s/usr/lib/aarch64-linux-gnu:%s/opt/conflib:%s/opt/old:%s/opt/extra",
             root, root, root, root, root, root);
    ASSERT_STR_EQ(conf, want, "ld.so.conf directories in file order, includes followed, comments, hwcap and other names skipped");

    /* a new .conf file counts at once (the directory changes) */
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d/zzz-new.conf", root);
    write_text(path, "/opt/new\n");
    struct timespec later[2] = { { 0, UTIME_OMIT }, { time(NULL) + 5, 0 } };
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d", root);
    utimensat(AT_FDCWD, path, later, 0);
    ldconf_dirs(conf, sizeof(conf));
    ASSERT_TRUE(strstr(conf, "/opt/new") != NULL, "a .conf file added is read");

    /* an edit of one counts after ldconfig (ld.so.cache changes), as on Linux */
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d/zzz-new.conf", root);
    write_text(path, "/opt/edited\n");
    ldconf_dirs(conf, sizeof(conf));
    ASSERT_TRUE(strstr(conf, "/opt/edited") == NULL, "an edit alone keeps the copy");
    snprintf(path, sizeof(path), "%s/etc/ld.so.cache", root);
    write_text(path, "cache");
    ldconf_dirs(conf, sizeof(conf));
    ASSERT_TRUE(strstr(conf, "/opt/edited") != NULL && strstr(conf, "/opt/new") == NULL, "after ldconfig the edit counts");

    /* the order ld.so gets: caller's own, RUNPATH, ld.so.conf, defaults */
    char ld_env[PATH_MAX * 2], lib_path[PATH_MAX * 6];
    snprintf(ld_env, sizeof(ld_env), "LD_LIBRARY_PATH=/home/me/lib:%s/usr/lib/aarch64-linux-gnu", root);
    char *env[] = { ld_env, NULL };
    build_ld_library_path(env, "/usr/lib/aarch64-linux-gnu/android", 0, NULL, lib_path, sizeof(lib_path));
    snprintf(want, sizeof(want), "%s/home/me/lib:%s/usr/lib/aarch64-linux-gnu/android:%s/usr/local/lib/aarch64-linux-gnu:%s/lib/aarch64-linux-gnu:%s/usr/lib/aarch64-linux-gnu:%s/opt/conflib:",
             root, root, root, root, root, root);
    ASSERT_TRUE(strncmp(lib_path, want, strlen(want)) == 0, "caller's own, then RUNPATH, then ld.so.conf, then the defaults");
    build_ld_library_path(env, NULL, 0, NULL, lib_path, sizeof(lib_path));
    snprintf(want, sizeof(want), "%s/home/me/lib:%s/usr/local/lib/aarch64-linux-gnu:", root, root);
    ASSERT_TRUE(strncmp(lib_path, want, strlen(want)) == 0, "without a RUNPATH ld.so.conf still comes before the defaults");

    /* no ld.so.conf at all: nothing */
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf", root); unlink(path);
    snprintf(path, sizeof(path), "%s/etc/ld.so.conf.d", root);
    char cmd[PATH_MAX * 2];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    ASSERT_EQ(system(cmd), 0, "cleanup");
    ldconf_dirs(conf, sizeof(conf));
    ASSERT_STR_EQ(conf, "", "without ld.so.conf there are no directories");

    memcpy(g_cortex_root, saved, sizeof(saved));
    g_cortex_root_len = saved_len;
    g_ldconf.valid = 0;

    /* where ldd's program is among ld.so's arguments */
    char *a1[] = { "ld.so", "/usr/bin/adb", NULL };
    char *a2[] = { "ld.so", "--list", "/usr/bin/adb", NULL };
    char *a3[] = { "ld.so", "--argv0", "x", "--verify", "prog", "arg", NULL };
    char *a4[] = { "ld.so", "--library-path", "/x", "prog", NULL };
    char *a5[] = { "ld.so", "--help", NULL };
    char *a6[] = { "ld.so", "--", "prog", NULL };
    int own = -1;
    ASSERT_EQ(ldso_program_index(a1, &own), 1, "ld.so PROGRAM");
    ASSERT_EQ(own, 0, "no --library-path of the caller's");
    ASSERT_EQ(ldso_program_index(a2, NULL), 2, "ld.so --list PROGRAM");
    ASSERT_EQ(ldso_program_index(a3, NULL), 4, "options with values are skipped");
    ASSERT_EQ(ldso_program_index(a4, &own), 3, "the program after the caller's own --library-path");
    ASSERT_EQ(own, 1, "the caller's --library-path is seen (and left as it is)");
    ASSERT_EQ(ldso_program_index(a5, NULL), -1, "no program");
    ASSERT_EQ(ldso_program_index(a6, NULL), 2, "after --");
}

/* lstat() of a link reads it again only when the hook rewrites what readlink() returns */
static void test_readlink_result_may_change(void) {
    char saved[PATH_MAX];
    size_t saved_len = g_cortex_root_len;
    memcpy(saved, g_cortex_root, sizeof(saved));
    snprintf(g_cortex_root, sizeof(g_cortex_root), "%s", "/data/user/0/org.cortex.terminal/files/cortex");
    g_cortex_root_len = strlen(g_cortex_root);

    ASSERT_EQ(readlink_result_may_change("/bin", 7), 0, "bin -> usr/bin is reported as it is");
    ASSERT_EQ(readlink_result_may_change("/usr/bin/awk", 21), 1, "an absolute link may point into the rootfs path");
    ASSERT_EQ(readlink_result_may_change("/usr/bin/awk", (long long)g_cortex_root_len), 1, "a link as long as the rootfs path");
    ASSERT_EQ(readlink_result_may_change("/usr/bin/x", 14), 0, "shorter than ../alternatives and the rootfs path");
    ASSERT_EQ(readlink_result_may_change("/usr/lib/libssl.so.3", 15), 0, "libssl.so.3.0.0: no way into /etc/alternatives from outside /etc");
    ASSERT_EQ(readlink_result_may_change("/usr/x", 18), 0, "one short of ../etc/alternatives");
    ASSERT_EQ(readlink_result_may_change("/usr/x", 19), 1, "../etc/alternatives from one directory below /");
    ASSERT_EQ(readlink_result_may_change("/etc/x", 15), 1, "a link in /etc is read from 15 characters on");
    ASSERT_EQ(readlink_result_may_change("/usr/../etc/foo/x", 15), 1, "a path with .. may be in /etc");
    ASSERT_EQ(readlink_result_may_change("//etc/foo/x", 15), 1, "and so may one with doubled slashes");
    ASSERT_EQ(readlink_result_may_change("/etc/foo/x", 15), 1, "../alternatives from next to /etc/alternatives may be normalized");
    ASSERT_EQ(readlink_result_may_change("/usr/bin/x", 19), 1, "../etc/alternatives may be normalized");
    ASSERT_EQ(readlink_result_may_change("/etc/alternatives/awk", 2), 1, "any ../ link in /etc/alternatives");
    ASSERT_EQ(readlink_result_may_change("/etc/alternatives/awk", 1), 0, "a one-character target cannot start with ..");
    ASSERT_EQ(readlink_result_may_change("relative/link", 30), 0, "relative link paths are only stripped of the rootfs");
    ASSERT_EQ(readlink_result_may_change("relative/link", 60), 1, "a long target of a relative path may hold the rootfs");

    /* the rule agrees with postprocess_readlink on every short target */
    const char *targets[] = { "usr/bin", "../lib", "mawk", "/bin/sh", "../../etc/x", "../etc/alternatives/awk",
                              "../alternatives", "../alternatives/vi" };
    const char *links[] = { "/bin", "/usr/bin/awk", "/etc/alternatives/awk", "/etc/foo/x", "rel" };
    for (size_t t = 0; t < sizeof(targets) / sizeof(targets[0]); t++) {
        for (size_t l = 0; l < sizeof(links) / sizeof(links[0]); l++) {
            char buf[PATH_MAX];
            size_t len = strlen(targets[t]);
            memcpy(buf, targets[t], len + 1);
            ssize_t out = postprocess_readlink(links[l], buf, (ssize_t)len, sizeof(buf));
            int changed = out != (ssize_t)len || memcmp(buf, targets[t], len) != 0;
            if (changed) {
                ASSERT_EQ(readlink_result_may_change(links[l], (long long)len), 1,
                          "a target postprocess_readlink changes is always read");
            }
        }
    }

    memcpy(g_cortex_root, saved, sizeof(saved));
    g_cortex_root_len = saved_len;
}

/* The real path of an open file keeps the rootfs in front of it: Bun and Zig programs find a path with
   readlink("/proc/self/fd/N") and go on with system calls of their own, which the hook does not map */
static void test_readlink_of_fd_links(void) {
    char saved[PATH_MAX];
    size_t saved_len = g_cortex_root_len;
    memcpy(saved, g_cortex_root, sizeof(saved));
    const char *root = "/data/user/0/org.cortex.terminal/files/cortex";
    snprintf(g_cortex_root, sizeof(g_cortex_root), "%s", root);
    g_cortex_root_len = strlen(g_cortex_root);

    ASSERT_TRUE(is_proc_fd_link("/proc/self/fd/3"), "/proc/self/fd/N is an fd link");
    ASSERT_TRUE(is_proc_fd_link("/proc/thread-self/fd/12"), "/proc/thread-self/fd/N is an fd link");
    ASSERT_TRUE(is_proc_fd_link("/proc/4242/fd/0"), "/proc/PID/fd/N is an fd link");
    ASSERT_TRUE(!is_proc_fd_link("/proc/self/exe"), "exe is not an fd link");
    ASSERT_TRUE(!is_proc_fd_link("/proc/self/cwd"), "cwd is not an fd link");
    ASSERT_TRUE(!is_proc_fd_link("/proc/self/fd/3/link"), "a path beneath an fd entry is not an fd link");
    ASSERT_TRUE(!is_proc_fd_link("/proc/self/fd/x"), "the name of a descriptor is a number");
    ASSERT_TRUE(!is_proc_fd_link("/proc/self/fd/"), "the directory itself is not a link");
    ASSERT_TRUE(!is_proc_fd_link("/proc/self/fdinfo/3"), "fdinfo is not an fd link");
    ASSERT_TRUE(!is_proc_fd_link("/proc/net/fd/3"), "only a PID or self is a process");
    ASSERT_TRUE(!is_proc_fd_link("/usr/proc/self/fd/3"), "only /proc");
    ASSERT_TRUE(!is_proc_fd_link(NULL), "no path");
    ASSERT_TRUE(!is_proc_fd_link("/proc/"), "a short path");

    char target[PATH_MAX];
    snprintf(target, sizeof(target), "%s/home", root);
    ssize_t len = (ssize_t)strlen(target);
    ssize_t out = postprocess_readlink("/proc/self/fd/7", target, len, sizeof(target));
    ASSERT_EQ(out, len, "an fd link keeps the length of the real path");
    ASSERT_TRUE(memcmp(target, root, strlen(root)) == 0, "an fd link keeps the real path");

    /* every other link is still shown as the Ubuntu path */
    snprintf(target, sizeof(target), "%s/home", root);
    len = (ssize_t)strlen(target);
    out = postprocess_readlink("/usr/lib/x", target, len, sizeof(target));
    ASSERT_EQ(out, 5, "another link has the rootfs taken off");
    ASSERT_TRUE(memcmp(target, "/home", 5) == 0, "another link is the Ubuntu path");

    memcpy(g_cortex_root, saved, sizeof(saved));
    g_cortex_root_len = saved_len;
}

/* postprocess_readlink() before it skipped the normalization of relative links without
   "alternatives": the reference for the test below */
static ssize_t reference_postprocess_readlink(const char *linkpath, char *buf, ssize_t ret, size_t bufsiz) {
    if (ret <= 0) return ret;
    if (g_cortex_root_len > 0 && !is_proc_fd_link(linkpath)) {
        size_t rlen = g_cortex_root_len;
        if ((size_t)ret >= rlen && memcmp(buf, g_cortex_root, rlen) == 0 && ((size_t)ret == rlen || buf[rlen] == '/')) {
            size_t new_len = ret - rlen;
            if (new_len == 0) {
                buf[0] = '/';
                return 1;
            }
            memmove(buf, buf + rlen, new_len);
            return (ssize_t)new_len;
        }
    }
    if (linkpath && linkpath[0] == '/' && (size_t)ret < PATH_MAX) {
        char link_copy[PATH_MAX];
        memcpy(link_copy, buf, ret);
        link_copy[ret] = '\0';
        if (strncmp(link_copy, "..", 2) == 0) {
            char parent[PATH_MAX];
            snprintf(parent, sizeof(parent), "%s", linkpath);
            char *last_slash = strrchr(parent, '/');
            if (last_slash) {
                if (last_slash == parent) *(last_slash + 1) = '\0';
                else *last_slash = '\0';
            }
            char combined[PATH_MAX * 2];
            snprintf(combined, sizeof(combined), "%s/%s", parent, link_copy);
            normalize_path(combined);
            if (strncmp(combined, "/etc/alternatives", 17) == 0 || strncmp(linkpath, "/etc/alternatives", 17) == 0) {
                size_t clen = strlen(combined);
                if (clen <= bufsiz) {
                    memcpy(buf, combined, clen);
                    return (ssize_t)clen;
                }
            }
        }
    }
    return ret;
}

/* The shortcut for relative links without "alternatives" gives what the full normalization gave */
static void test_postprocess_readlink_matches_reference(void) {
    char saved[PATH_MAX];
    size_t saved_len = g_cortex_root_len;
    memcpy(saved, g_cortex_root, sizeof(saved));
    const char *roots[] = { "", "/data/user/0/org.cortex.terminal/files/cortex" };
    const char *links[] = { "/usr/bin/awk", "/usr/lib/x86_64-linux-gnu/libz.so", "/etc/alternatives/awk", "/etc/foo/x",
                            "/etc/x", "/usr/../etc/alternatives/vi", "/etc/alternativesX/y", "/a/alternatives/b",
                            "/", "/x", "rel/link", "/usr/share/doc/libc6", "/proc/self/fd/3" };
    const char *targets[] = { "../lib/x", "..", "../", "../..", "../../..", "../alternatives", "../alternatives/vi",
                              "../../etc/alternatives/awk", "../etc/alternatives", "../alternativesX/y", "../a/../alternatives/z",
                              "../../usr/bin/mawk", "../share/doc/libc-bin", "..foo", "../../../../../../etc/alternatives/x",
                              "mawk", "/etc/alternatives/awk", ".", "./x", "../.alternatives" };
    int mismatches = 0;
    for (size_t r = 0; r < sizeof(roots) / sizeof(roots[0]); r++) {
        cortex_set_root(roots[r], strlen(roots[r]));
        for (size_t l = 0; l < sizeof(links) / sizeof(links[0]); l++) {
            for (size_t t = 0; t < sizeof(targets) / sizeof(targets[0]); t++) {
                char got[PATH_MAX], want[PATH_MAX];
                size_t len = strlen(targets[t]);
                memcpy(got, targets[t], len + 1);
                memcpy(want, targets[t], len + 1);
                for (size_t bufsiz = 8; bufsiz <= sizeof(got); bufsiz = bufsiz < 64 ? bufsiz * 2 : sizeof(got)) {
                    memcpy(got, targets[t], len + 1);
                    memcpy(want, targets[t], len + 1);
                    ssize_t g = postprocess_readlink(links[l], got, (ssize_t)len, bufsiz);
                    ssize_t w = reference_postprocess_readlink(links[l], want, (ssize_t)len, bufsiz);
                    if (g != w || (g > 0 && memcmp(got, want, (size_t)g) != 0)) {
                        if (mismatches++ < 5) fprintf(stderr, "postprocess_readlink(%s -> %s, %zu): %zd, reference %zd\n", links[l], targets[t], bufsiz, g, w);
                    }
                    if (bufsiz == sizeof(got)) break;
                }
            }
        }
    }
    ASSERT_EQ(mismatches, 0, "postprocess_readlink gives what it gave before the shortcut");
    memcpy(g_cortex_root, saved, sizeof(saved));
    g_cortex_root_len = saved_len;
}

/* cortex_copy_cstr leaves the same string as strncpy and a NUL in the last byte, without the zeros */
static void test_copy_cstr(void) {
    const char *srcs[] = { "", "a", "abcdef", "0123456789abcdef" };
    for (size_t s = 0; s < sizeof(srcs) / sizeof(srcs[0]); s++) {
        for (size_t size = 1; size <= 20; size++) {
            char got[24], want[24];
            memset(got, 'Z', sizeof(got));
            memset(want, 'Z', sizeof(want));
            size_t n = cortex_copy_cstr(got, size, srcs[s]);
            strncpy(want, srcs[s], size - 1);
            want[size - 1] = '\0';
            ASSERT_STR_EQ(got, want, "cortex_copy_cstr copies like strncpy");
            ASSERT_EQ((long long)n, (long long)strlen(want), "cortex_copy_cstr returns the length copied");
            ASSERT_TRUE(n + 1 >= size || got[n + 1] == 'Z', "cortex_copy_cstr writes nothing past the string");
        }
    }
}

static void test_path_helpers(void) {
    /* cortex_append truncates exactly like snprintf */
    const char *pieces[] = { "", "a", "abc", "0123456789" };
    int bad = 0;
    for (size_t size = 1; size < 16; size++) {
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                char got[32], want[32];
                memset(got, 'x', sizeof(got));
                size_t n = cortex_append(got, size, 0, pieces[i], strlen(pieces[i]));
                n = cortex_append(got, size, n, pieces[j], strlen(pieces[j]));
                snprintf(want, size, "%s%s", pieces[i], pieces[j]);
                if (strcmp(got, want) != 0 || n != strlen(want) || got[size] != 'x') bad++;
            }
        }
    }
    ASSERT_EQ(bad, 0, "cortex_append must truncate like snprintf and never write past the buffer");

    cortex_set_root("/data/data/org.cortex.terminal/files/cortex", 43);
    char alt[PATH_MAX];
    ASSERT_EQ(usrmerge_alt_path("/usr/bin/foo", alt, sizeof(alt)), CORTEX_USRMERGE_BIN, "/usr/bin pair");
    ASSERT_STR_EQ(alt, "/data/data/org.cortex.terminal/files/cortex/bin/foo", "/usr/bin/foo -> /bin/foo");
    ASSERT_EQ(usrmerge_alt_path("/bin/foo", alt, sizeof(alt)), CORTEX_USRMERGE_BIN, "/bin pair");
    ASSERT_STR_EQ(alt, "/data/data/org.cortex.terminal/files/cortex/usr/bin/foo", "/bin/foo -> /usr/bin/foo");
    ASSERT_EQ(usrmerge_alt_path("/usr/sbin/foo", alt, sizeof(alt)), CORTEX_USRMERGE_SBIN, "/usr/sbin pair");
    ASSERT_STR_EQ(alt, "/data/data/org.cortex.terminal/files/cortex/sbin/foo", "/usr/sbin/foo -> /sbin/foo");
    ASSERT_EQ(usrmerge_alt_path("/sbin/foo", alt, sizeof(alt)), CORTEX_USRMERGE_SBIN, "/sbin pair");
    ASSERT_STR_EQ(alt, "/data/data/org.cortex.terminal/files/cortex/usr/sbin/foo", "/sbin/foo -> /usr/sbin/foo");
    ASSERT_EQ(usrmerge_alt_path("/usr/local/bin/foo", alt, sizeof(alt)), 0, "no pair for /usr/local/bin");
    ASSERT_EQ(usrmerge_alt_path("/usr/bin", alt, sizeof(alt)), 0, "the directory itself has no pair");

    char sub[] = "/data/data/org.cortex.terminal/files/cortex/etc/x";
    ASSERT_STR_EQ(get_rootfs_subpath(sub), "/etc/x", "subpath inside the rootfs");
    ASSERT_TRUE(get_rootfs_subpath("/data/data/org.cortex.terminal/files/cortexX/etc") == NULL,
                "a longer directory name is not inside the rootfs");

    /* library search path: multiarch first, every directory once */
    char dirs[4096];
    size_t len = append_rootfs_lib_dirs(dirs, sizeof(dirs), 0, 0);
    ASSERT_EQ(len, strlen(dirs), "returned length");
    const char *first = "/data/data/org.cortex.terminal/files/cortex/lib/aarch64-linux-gnu:"
                        "/data/data/org.cortex.terminal/files/cortex/usr/lib/aarch64-linux-gnu:";
    ASSERT_TRUE(strncmp(dirs, first, strlen(first)) == 0, "aarch64 multiarch directories come first");
    int entries = 1;
    for (const char *p = dirs; *p; p++) entries += (*p == ':');
    ASSERT_EQ(entries, 13, "13 library directories");
    char with_sep[16] = "x";
    append_rootfs_lib_dirs(with_sep, sizeof(with_sep), 1, 1);
    ASSERT_TRUE(strncmp(with_sep, "x:/data", 7) == 0, "separate=1 starts with ':'");

    /* the caller's list that is this list already adds nothing, a part of it only what it lacks */
    char merged[4096];
    size_t used = (size_t)snprintf(merged, sizeof(merged), "%s", dirs);
    size_t merged_len = append_rootfs_lib_dirs_missing_from(merged, sizeof(merged), used, 1, dirs);
    ASSERT_EQ(merged_len, used, "the same list adds no directory");
    ASSERT_STR_EQ(merged, dirs, "and leaves the list as it was");
    const char *root = "/data/data/org.cortex.terminal/files/cortex";
    char caller[512];
    snprintf(caller, sizeof(caller), "%s/usr/lib/aarch64-linux-gnu:/opt/own/lib:%s/lib", root, root);
    used = (size_t)snprintf(merged, sizeof(merged), "%s", caller);
    append_rootfs_lib_dirs_missing_from(merged, sizeof(merged), used, 1, caller);
    char expect_first[512];
    snprintf(expect_first, sizeof(expect_first), "%s:%s/lib/aarch64-linux-gnu:", caller, root);
    ASSERT_TRUE(strncmp(merged, expect_first, strlen(expect_first)) == 0,
                "the caller's directories stay first, the missing ones follow in the usual order");
    entries = 1;
    for (const char *p = merged; *p; p++) entries += (*p == ':');
    ASSERT_EQ(entries, 13 + 1, "13 directories of the rootfs, and the caller's own one");
    char only_root[4096];
    append_rootfs_lib_dirs_missing_from(only_root, sizeof(only_root), 0, 0, "");
    ASSERT_STR_EQ(only_root, dirs, "no list of the caller's adds all of them, without a leading ':'");
    char prefix_only[256];
    snprintf(prefix_only, sizeof(prefix_only), "%s/lib/aarch64-linux-gnu-extra", root);
    used = (size_t)snprintf(merged, sizeof(merged), "%s", prefix_only);
    append_rootfs_lib_dirs_missing_from(merged, sizeof(merged), used, 1, prefix_only);
    entries = 1;
    for (const char *p = merged; *p; p++) entries += (*p == ':');
    ASSERT_EQ(entries, 13 + 1, "a directory whose name only begins like one of the list is not that one");

    /* SELinux label filtering of listxattr() results */
    char list1[] = "user.a\0security.selinux\0user.b";
    ssize_t n1 = drop_selinux_xattr(list1, (ssize_t)sizeof(list1));
    ASSERT_EQ(n1, 14, "security.selinux removed from the middle");
    ASSERT_EQ(memcmp(list1, "user.a\0user.b", 14), 0, "other names kept in order");
    char list2[] = "security.selinux";
    ASSERT_EQ(drop_selinux_xattr(list2, (ssize_t)sizeof(list2)), 0, "only security.selinux -> empty list");
    char list3[] = "security.selinuxX\0user.c";
    ASSERT_EQ(drop_selinux_xattr(list3, (ssize_t)sizeof(list3)), (ssize_t)sizeof(list3), "similar names are kept");
    char list4[] = "user.d\0security.selinux";
    ASSERT_EQ(drop_selinux_xattr(list4, 10), 10, "an entry cut off by the length is kept as is");
    ASSERT_EQ(drop_selinux_xattr(NULL, -1), -1, "errors pass through");
    ASSERT_TRUE(is_selinux_xattr("security.selinux") && !is_selinux_xattr("security.capability") && !is_selinux_xattr(NULL),
                "is_selinux_xattr");
    cortex_set_root("", 0);
}

/* Writes an ELF header with `phnum` program headers of type 1 (PT_LOAD) at `phoff`, the one at
 * `interp_index` (-1: none) being PT_INTERP. Returns the file size. */
static size_t make_elf(unsigned char *out, size_t cap, int is64, uint64_t phoff, uint16_t phentsize,
                       uint16_t phnum, int interp_index, uint16_t machine) {
    memset(out, 0, cap);
    out[0] = 0x7f; out[1] = 'E'; out[2] = 'L'; out[3] = 'F';
    out[4] = is64 ? 2 : 1;
    out[5] = 1;
    out[18] = (unsigned char)(machine & 0xff);
    out[19] = (unsigned char)(machine >> 8);
    if (is64) {
        memcpy(out + 32, &phoff, sizeof(phoff));
        memcpy(out + 54, &phentsize, sizeof(phentsize));
        memcpy(out + 56, &phnum, sizeof(phnum));
    } else {
        uint32_t off32 = (uint32_t)phoff;
        memcpy(out + 28, &off32, sizeof(off32));
        memcpy(out + 42, &phentsize, sizeof(phentsize));
        memcpy(out + 44, &phnum, sizeof(phnum));
    }
    size_t end = (size_t)phoff + (size_t)phnum * phentsize;
    if (end > cap) end = cap;
    for (uint16_t i = 0; i < phnum; i++) {
        size_t off = (size_t)phoff + (size_t)i * phentsize;
        if (off + 4 > cap) break;
        uint32_t type = (i == interp_index) ? 3 : 1;
        memcpy(out + off, &type, sizeof(type));
    }
    return end < 64 ? 64 : end;
}

/* 12. Reading PT_INTERP from the buffer must agree with check_elf_dynamic() reading the file */
static void test_exec_probe(void) {
    char tmp_dir[PATH_MAX];
    snprintf(tmp_dir, sizeof(tmp_dir), "%s/cortex_probe_test_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(tmp_dir) != NULL, "mkdtemp probe dir");
    char file[PATH_MAX + 64];
    snprintf(file, sizeof(file), "%s/prog", tmp_dir);

    static unsigned char elf[8192];
    /* 252: the first header straddles the end of the 255-byte buffer */
    const uint64_t phoffs[] = { 64, 52, 120, 200, 240, 252, 300 };
    const uint16_t phnums[] = { 1, 2, 3, 9, 200 };
    const int interps[] = { -1, 0, 1, 2, 8, 150 };
    int disagree = 0, buffered = 0, from_file = 0, cases = 0;
    for (int is64 = 0; is64 <= 1; is64++) {
        uint16_t ent = is64 ? 56 : 32;
        for (size_t a = 0; a < sizeof(phoffs) / sizeof(phoffs[0]); a++) {
            for (size_t b = 0; b < sizeof(phnums) / sizeof(phnums[0]); b++) {
                for (size_t c = 0; c < sizeof(interps) / sizeof(interps[0]); c++) {
                    size_t size = make_elf(elf, sizeof(elf), is64, phoffs[a], ent, phnums[b], interps[c], is64 ? 183 : 40);
                    int fd = open(file, O_RDWR | O_CREAT | O_TRUNC, 0644);
                    if (fd < 0) { disagree++; continue; }
                    fchmod(fd, 0644); /* independent of the umask */
                    ssize_t w = write(fd, elf, size);
                    (void)w;
                    lseek(fd, 0, SEEK_SET);
                    unsigned char head[256];
                    memset(head, 0xAA, sizeof(head)); /* anything read past n shows up */
                    ssize_t n = read(fd, head, 255);
                    int from_buffer = elf_interp_in_buffer(head, n);
                    int expected = check_elf_dynamic(fd, head, n);
                    close(fd);
                    if (from_buffer >= 0) {
                        buffered++;
                        if (from_buffer != expected) disagree++;
                    } else {
                        from_file++;
                    }
                    struct exec_probe probe;
                    probe_exec_file(file, &probe);
                    if (!probe.is_elf || probe.is_dynamic != expected || probe.e_machine != (is64 ? 183 : 40)) disagree++;
                    if (probe.is_dynamic && (probe.mode & 0777) != 0644) disagree++;
                    cases++;
                }
            }
        }
    }
    ASSERT_EQ(disagree, 0, "buffer and file reads must agree on PT_INTERP, machine and mode");
    ASSERT_TRUE(buffered > 0 && from_file > 0, "both the buffer path and the file fallback must be exercised");
    ASSERT_TRUE(cases == 420, "all generated ELF layouts were checked");

    /* malformed headers are not dynamic, whichever way they are read */
    unsigned char bad[255];
    size_t size = make_elf(elf, sizeof(elf), 1, 64, 1, 1, 0, 183);
    memcpy(bad, elf, sizeof(bad));
    ASSERT_EQ(elf_interp_in_buffer(bad, (ssize_t)size), 0, "phentsize=1 is rejected");
    make_elf(elf, sizeof(elf), 1, UINT64_MAX - 10, 56, 1, 0, 183);
    memcpy(bad, elf, sizeof(bad));
    ASSERT_EQ(elf_interp_in_buffer(bad, (ssize_t)sizeof(bad)), 0, "an overflowing phoff is rejected");
    ASSERT_EQ(elf_interp_in_buffer((const unsigned char *)"#!/bin/sh\n", 10), 0, "a script is not ELF");

    int fd = open(file, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    ASSERT_TRUE(fd >= 0, "create script");
    ssize_t w = write(fd, "#!/usr/bin/env python3 -u\nprint(1)\n", 35);
    (void)w;
    close(fd);
    struct exec_probe probe;
    probe_exec_file(file, &probe);
    ASSERT_TRUE(!probe.is_elf && probe.n == 35 && probe.hdr[0] == '#' && probe.hdr[1] == '!', "script header is read");
    ASSERT_EQ(probe.hdr[35], '\0', "header is NUL-terminated");
    char missing[PATH_MAX + 64];
    snprintf(missing, sizeof(missing), "%s/missing", tmp_dir);
    probe_exec_file(missing, &probe);
    ASSERT_TRUE(probe.n == -1 && !probe.is_elf && !probe.is_dynamic, "missing file");

    rm_rf(tmp_dir);
}

/* 13. "#!" parsing and the argv given to interpreters and ld.so */
static void test_exec_argv(void) {
    char *interp, *arg;
    char h1[] = "#!/bin/sh\necho hi\n";
    parse_shebang(h1, &interp, &arg);
    ASSERT_STR_EQ(interp, "/bin/sh", "plain interpreter");
    ASSERT_TRUE(arg == NULL, "no argument");
    char h2[] = "#! /usr/bin/env python3\n";
    parse_shebang(h2, &interp, &arg);
    ASSERT_STR_EQ(interp, "/usr/bin/env", "space after #!");
    ASSERT_STR_EQ(arg, "python3", "one argument");
    char h3[] = "#!\t/bin/bash  -e -x";
    parse_shebang(h3, &interp, &arg);
    ASSERT_STR_EQ(interp, "/bin/bash", "tab after #!, no newline");
    ASSERT_STR_EQ(arg, "-e -x", "the rest of the line is one argument, as with the kernel");

    char *argv1[] = { "ignored-argv0", "a", "b", NULL };
    char **v = build_script_argv("/r/usr/bin/python3", "-u", "./x.py", argv1);
    ASSERT_TRUE(v != NULL, "script argv");
    ASSERT_STR_EQ(v[0], "/r/usr/bin/python3", "interpreter first");
    ASSERT_STR_EQ(v[1], "-u", "then its argument");
    ASSERT_STR_EQ(v[2], "./x.py", "then the script as the caller named it");
    ASSERT_STR_EQ(v[3], "a", "then the arguments");
    ASSERT_TRUE(v[4] != NULL && strcmp(v[4], "b") == 0 && v[5] == NULL, "argv0 of the script is dropped");
    free(v);
    v = build_script_argv("/r/bin/sh", NULL, "/r/tmp/s.sh", argv1);
    ASSERT_TRUE(v && strcmp(v[1], "/r/tmp/s.sh") == 0 && strcmp(v[2], "a") == 0, "no interpreter argument");
    free(v);

    v = build_ldso_argv("/r/lib/ld.so", "/r/usr/lib/libcortex-hook.so", "/r/lib", "/r/usr/bin/true", "true", argv1);
    ASSERT_TRUE(v != NULL, "ld.so argv");
    const char *want[] = { "/r/lib/ld.so", "--preload", "/r/usr/lib/libcortex-hook.so", "--library-path", "/r/lib",
                           "--argv0", "ignored-argv0", "/r/usr/bin/true", "a", "b", NULL };
    int ok = 1;
    for (int i = 0; want[i] || v[i]; i++) {
        if (!want[i] || !v[i] || strcmp(want[i], v[i]) != 0) { ok = 0; break; }
    }
    ASSERT_TRUE(ok, "ld.so [--preload hook] --library-path dirs --argv0 argv0 program args");
    free(v);
    char *argv0[] = { NULL };
    v = build_ldso_argv("/r/lib/ld.so", NULL, "/r/lib", "/r/usr/bin/true", "true", argv0);
    ASSERT_TRUE(v && strcmp(v[1], "--library-path") == 0 && strcmp(v[4], "true") == 0 && v[6] == NULL,
                "no hook, empty argv: argv0 falls back to the program name");
    free(v);

    cortex_set_root("/r", 2);
    ASSERT_TRUE(is_host_interpreter("/system/bin/sh"), "Android shell");
    ASSERT_TRUE(is_host_interpreter("/data/local/tmp/x"), "outside the rootfs");
    ASSERT_TRUE(!is_host_interpreter("/r/usr/bin/python3"), "rootfs interpreter");

    /* #81: shebang scripts must never expose $CORTEX_ROOT unless handled by a host interpreter */
    const char *fake_root = "/data/user/0/org.cortex.terminal/files/cortex";
    cortex_set_root(fake_root, strlen(fake_root));
    ASSERT_STR_EQ(
        script_arg_path_for("/usr/local/bin/dsh", "/data/user/0/org.cortex.terminal/files/cortex/usr/local/bin/dsh", 0, 1),
        "/usr/local/bin/dsh",
        "Ubuntu path keeps Ubuntu spelling");
    ASSERT_STR_EQ(
        script_arg_path_for("/data/user/0/org.cortex.terminal/files/cortex/usr/local/bin/dsh",
                            "/data/user/0/org.cortex.terminal/files/cortex/usr/local/bin/dsh", 0, 1),
        "/usr/local/bin/dsh",
        "Android backing path spelling strips CORTEX_ROOT");
    ASSERT_STR_EQ(
        script_arg_path_for("./dsh", "/data/user/0/org.cortex.terminal/files/cortex/usr/local/bin/dsh", 0, 1),
        "/usr/local/bin/dsh",
        "relative symlink inside rootfs strips CORTEX_ROOT so realpath stays in Ubuntu");
    ASSERT_STR_EQ(
        script_arg_path_for("./build.sh", "/data/user/0/org.cortex.terminal/files/cortex/tmp/build.sh", 0, 0),
        "./build.sh",
        "relative regular script keeps caller spelling");
    ASSERT_STR_EQ(
        script_arg_path_for("/system/bin/sh", "/data/user/0/org.cortex.terminal/files/cortex/tmp/host.sh", 1, 0),
        "/data/user/0/org.cortex.terminal/files/cortex/tmp/host.sh",
        "host interpreter still receives real backing path");
    cortex_set_root("", 0);
}

/* 14. ld.so lookup by machine type (what execve()/posix_spawn() use) */
static void test_find_dynamic_linker_for_machine(void) {
    char tmp_root[PATH_MAX];
    snprintf(tmp_root, sizeof(tmp_root), "%s/cortex_ldm_test_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(tmp_root) != NULL, "mkdtemp ld root");
    char dir[PATH_MAX + 64], ld[PATH_MAX + 64];
    snprintf(dir, sizeof(dir), "%s/lib", tmp_root);
    mkdir(dir, 0755);
    snprintf(ld, sizeof(ld), "%s/lib/ld-linux-aarch64.so.1", tmp_root);
    int fd = open(ld, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    ASSERT_TRUE(fd >= 0, "create ld.so");
    close(fd);

    char out[PATH_MAX];
    ASSERT_EQ(find_dynamic_linker_for_machine(tmp_root, 183, out, sizeof(out)), 1, "aarch64 program");
    ASSERT_STR_EQ(out, ld, "aarch64 ld.so");
    ASSERT_EQ(find_dynamic_linker_for_machine(tmp_root, 183, out, sizeof(out)), 1, "second lookup (cached)");
    ASSERT_STR_EQ(out, ld, "cached aarch64 ld.so");
    ASSERT_EQ(find_dynamic_linker_for_machine(tmp_root, 40, out, sizeof(out)), 0, "no armhf ld.so in this root");
    ASSERT_EQ(find_dynamic_linker_for_machine("", 183, out, sizeof(out)), 0, "no root");
    rm_rf(tmp_root);
}

/* 15. posix_spawn() must not hand POSIX_SPAWN_RESETIDS to glibc (its child would die of SIGSYS) */
static void test_spawn_attr_without_resetids(void) {
    posix_spawnattr_t attr, copy;
    ASSERT_EQ(posix_spawnattr_init(&attr), 0, "init attr");
    ASSERT_TRUE(spawn_attr_for_android(NULL, &copy) == NULL, "no attributes stay none");

    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETPGROUP);
    ASSERT_TRUE(spawn_attr_for_android(&attr, &copy) == &attr, "attributes without RESETIDS are passed on as they are");

    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setpgroup(&attr, 1234);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_RESETIDS | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP);

    const posix_spawnattr_t *got = spawn_attr_for_android(&attr, &copy);
    ASSERT_TRUE(got == &copy, "RESETIDS attributes are replaced by a copy");
    short flags = 0;
    posix_spawnattr_getflags(got, &flags);
    ASSERT_EQ(flags, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP, "RESETIDS dropped, the other flags kept");
    sigset_t got_defaults;
    posix_spawnattr_getsigdefault(got, &got_defaults);
    ASSERT_TRUE(sigismember(&got_defaults, SIGPIPE) == 1, "signal set kept");
    pid_t group = 0;
    posix_spawnattr_getpgroup(got, &group);
    ASSERT_EQ(group, 1234, "process group kept");

    posix_spawnattr_getflags(&attr, &flags);
    ASSERT_TRUE((flags & POSIX_SPAWN_RESETIDS) != 0, "the caller's attributes are not modified");
    posix_spawnattr_destroy(&attr);
    posix_spawnattr_destroy(&copy);
}

/* #84: the rootfs reached as /data/data/PKG while CORTEX_ROOT says /data/user/0/PKG (and the other way) */
static void test_root_alias(void) {
    char buf[PATH_MAX];
    const char *u = "/data/user/0/org.cortex.terminal/files/cortex";
    cortex_set_root(u, strlen(u));
    ASSERT_STR_EQ(g_cortex_root_alias, "/data/data/org.cortex.terminal/files/cortex", "alias of /data/user/0");
    ASSERT_STR_EQ(rewrite_path_in_root("/data/data/org.cortex.terminal/files/cortex/usr/bin/../libexec/cc1", buf, sizeof(buf)),
                  "/data/user/0/org.cortex.terminal/files/cortex/usr/bin/../libexec/cc1", "alias path mapped to CORTEX_ROOT");
    ASSERT_STR_EQ(rewrite_path_in_root("/data/data/org.cortex.terminal/files/cortex", buf, sizeof(buf)), u, "alias root itself");
    ASSERT_STR_EQ(rewrite_path_in_root("/data/data/org.cortex.terminal/files/cortexX/a", buf, sizeof(buf)),
                  "/data/data/org.cortex.terminal/files/cortexX/a", "no component boundary: Android's path");
    ASSERT_STR_EQ(rewrite_path_in_root("/data/data/other.app/x", buf, sizeof(buf)), "/data/data/other.app/x", "another app");
    ASSERT_EQ(rootfs_prefix_len("/data/data/org.cortex.terminal/files/cortex/home"), 43, "prefix length of the alias");
    ASSERT_EQ(rootfs_prefix_len("/data/user/0/org.cortex.terminal/files/cortex/home"), 45, "prefix length of the root");
    ASSERT_EQ(rootfs_prefix_len("/data/user/0/org.cortex.terminal/files/cortexX"), 0, "not the rootfs");
    ASSERT_TRUE(is_in_cortex_home("/data/data/org.cortex.terminal/files/cortex/home/x"), "home through the alias");

    char link[PATH_MAX];
    strcpy(link, "/data/data/org.cortex.terminal/files/cortex/usr/bin/gcc-15");
    ssize_t n = postprocess_readlink("/usr/bin/gcc", link, (ssize_t)strlen(link), sizeof(link));
    link[n] = '\0';
    ASSERT_STR_EQ(link, "/usr/bin/gcc-15", "readlink strips the alias like the root");

    const char *d = "/data/data/org.cortex.terminal/files/cortex";
    cortex_set_root(d, strlen(d));
    ASSERT_STR_EQ(rewrite_path_in_root("/data/user/0/org.cortex.terminal/files/cortex/etc", buf, sizeof(buf)),
                  "/data/data/org.cortex.terminal/files/cortex/etc", "the other direction");
    cortex_set_root("/r", 2);
    ASSERT_EQ(g_cortex_root_alias_len, 0, "no alias for other roots");
    cortex_set_root("", 0);
}


/* 32-bit ARM: the older calls Android refuses an app are made again as bionic's (armeabi-v7a: apt's
   "chmod ... failed (38: Function not implemented)"). The input numbers are ARM EABI's on any host. */
static void test_sigsys_arm32_legacy(void) {
    char dir[] = "/tmp/cortex-arm32-XXXXXX";
    ASSERT_TRUE(mkdtemp(dir) != NULL, "temporary directory");
    char f[PATH_MAX], l[PATH_MAX], s[PATH_MAX], d[PATH_MAX];
    snprintf(f, sizeof(f), "%s/f", dir);
    snprintf(l, sizeof(l), "%s/l", dir);
    snprintf(s, sizeof(s), "%s/s", dir);
    snprintf(d, sizeof(d), "%s/d", dir);
    int fd = open(f, O_CREAT | O_WRONLY, 0644);
    ASSERT_TRUE(fd >= 0, "file made");
    close(fd);
    struct stat st;
    ASSERT_EQ(sigsys_arm32_legacy(15, (long)f, 0600, 0, 0), 0, "chmod as fchmodat");
    ASSERT_EQ(stat(f, &st) == 0 ? (long)(st.st_mode & 07777) : -1L, 0600, "the mode changed");
    ASSERT_EQ(sigsys_arm32_legacy(9, (long)f, (long)l, 0, 0), 0, "link as linkat");
    ASSERT_EQ(stat(l, &st) == 0 ? (long)st.st_nlink : -1L, 2, "two names");
    ASSERT_EQ(sigsys_arm32_legacy(83, (long)"f", (long)s, 0, 0), 0, "symlink as symlinkat");
    char t[16] = {0};
    ASSERT_EQ(readlink(s, t, sizeof(t) - 1), 1, "the link's target");
    ASSERT_EQ(sigsys_arm32_legacy(212, (long)f, (long)getuid(), (long)getgid(), 0), 0, "chown32 as fchownat");
    ASSERT_EQ(sigsys_arm32_legacy(198, (long)s, -1L, -1L, 0), 0, "lchown32 of a link");
    ASSERT_EQ(sigsys_arm32_legacy(182, (long)f, 0xffff, 0xffff, 0), 0, "chown with 16-bit ids, 0xffff left alone");
    ASSERT_EQ(mkdir(d, 0755), 0, "directory made");
    ASSERT_EQ(sigsys_arm32_legacy(40, (long)d, 0, 0, 0), 0, "rmdir as unlinkat(AT_REMOVEDIR)");
    ASSERT_TRUE(access(d, F_OK) != 0, "the directory is gone");
    ASSERT_EQ(sigsys_arm32_legacy(40, (long)f, 0, 0, 0), -ENOTDIR, "rmdir of a file: the kernel's errno");
    ASSERT_EQ(sigsys_arm32_legacy(15, (long)"/nonexistent/x", 0600, 0, 0), -ENOENT, "chmod of a missing file");
    ASSERT_EQ(sigsys_arm32_legacy(65, 0, 0, 0, 0), (long)getpgrp(), "getpgrp as getpgid(0)");
    /* the desktop's picture loader sizes its shared memory with it: ENOSYS left the desktop black */
    fd = open(f, O_RDWR);
    ASSERT_EQ(sigsys_arm32_legacy(93, fd, 4096, 0, 0), 0, "ftruncate, longer");
    ASSERT_EQ(fstat(fd, &st) == 0 ? (long)st.st_size : -1L, 4096, "the new size");
    ASSERT_EQ(sigsys_arm32_legacy(93, fd, 7, 0, 0), 0, "ftruncate, shorter");
    ASSERT_EQ(fstat(fd, &st) == 0 ? (long)st.st_size : -1L, 7, "the new size again");
    ASSERT_EQ(sigsys_arm32_legacy(93, fd, -1, 0, 0), -EINVAL, "ftruncate to a negative length");
    close(fd);
    ASSERT_EQ(sigsys_arm32_legacy(93, -1, 7, 0, 0), -EBADF, "ftruncate of no file");
    int sv[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0, "socket pair");
    ASSERT_EQ(sigsys_arm32_legacy(289, sv[0], (long)"hi", 2, 0), 2, "send as sendto");
    char rb[4] = {0};
    ASSERT_EQ(sigsys_arm32_legacy(291, sv[1], (long)rb, sizeof(rb), 0), 2, "recv as recvfrom");
    ASSERT_STR_EQ(rb, "hi", "what was sent");
    close(sv[0]);
    close(sv[1]);
    ASSERT_EQ(sigsys_arm32_legacy(4, 0, 0, 0, 0), LONG_MIN, "any other call is left to the handler");
    unlink(s);
    unlink(l);
    unlink(f);
    rmdir(dir);
}

/* openat2() with RESOLVE_* flags emulated (kernels before 5.6, #84), against the kernel's own where it has one */
static long raw_openat2(int dirfd, const char *path, int flags, uint64_t resolve) {
    struct { uint64_t flags, mode, resolve; } how = { (uint64_t)(unsigned)flags, 0, resolve };
    return syscall(437, dirfd, path, &how, sizeof(how));
}

static void test_openat2_walk(void) {
    char base[PATH_MAX];
    snprintf(base, sizeof(base), "%s/cortex_openat2_XXXXXX", get_test_tmp_dir());
    ASSERT_TRUE(mkdtemp(base) != NULL, "temp dir");
    char p[PATH_MAX + 64];
    snprintf(p, sizeof(p), "%s/in", base); mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/in/d", base); mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/in/d/f", base); close(open(p, O_CREAT | O_WRONLY, 0644));
    snprintf(p, sizeof(p), "%s/out", base); close(open(p, O_CREAT | O_WRONLY, 0644));
    snprintf(p, sizeof(p), "%s/in/rel", base); symlink("d/f", p);
    snprintf(p, sizeof(p), "%s/in/up", base); symlink("../out", p);
    snprintf(p, sizeof(p), "%s/in/abs", base); symlink("/etc", p);
    snprintf(p, sizeof(p), "%s/in/dl", base); symlink("d", p);
    snprintf(p, sizeof(p), "%s/in/loop", base); symlink("loop", p);
    snprintf(p, sizeof(p), "%s/in", base);
    int dfd = open(p, O_PATH | O_DIRECTORY);
    ASSERT_TRUE(dfd >= 0, "open the scope");

    static const char *const paths[] = {
        "d", "d/", "d/f", "d/f/", "./d/./f", "d/../d/f", "..", "../out", "d/../../out", "rel", "up", "abs",
        "abs/hostname", "dl/f", "dl/", "loop", "missing", "missing/x", "/etc", "d//f", ".", "rel/", NULL,
    };
    static const uint64_t resolves[] = { 0x08, 0x10, 0x04, 0x0c, 0x14 };
    static const int flagsets[] = {
        O_RDONLY | O_CLOEXEC, O_PATH | O_CLOEXEC, O_PATH | O_NOFOLLOW | O_CLOEXEC,
        O_RDONLY | O_DIRECTORY | O_CLOEXEC, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC,
    };
    errno = 0;
    long probe = raw_openat2(dfd, "d", O_PATH, 0x08);
    int have_kernel = probe >= 0;
    if (probe >= 0) close((int)probe);
    if (!have_kernel) fprintf(stderr, "SKIP the comparison with the kernel's openat2: not available here\n");

    int mismatches = 0;
    for (size_t r = 0; r < sizeof(resolves) / sizeof(resolves[0]); r++) {
        for (size_t f = 0; f < sizeof(flagsets) / sizeof(flagsets[0]); f++) {
            for (int i = 0; paths[i]; i++) {
                errno = 0;
                int got = cortex_openat2_walk(dfd, paths[i], flagsets[f], 0, resolves[r]);
                int got_err = got < 0 ? errno : 0;
                struct stat gs, ks;
                if (got >= 0) fstat(got, &gs);
                if (have_kernel) {
                    errno = 0;
                    long want = raw_openat2(dfd, paths[i], flagsets[f], resolves[r]);
                    int want_err = want < 0 ? errno : 0;
                    if (want >= 0) fstat((int)want, &ks);
                    int same = (got >= 0) == (want >= 0) &&
                               (got < 0 ? got_err == want_err : (gs.st_ino == ks.st_ino && gs.st_dev == ks.st_dev));
                    if (!same) {
                        fprintf(stderr, "openat2 mismatch: path='%s' flags=%#x resolve=%#llx got=%d/%s want=%ld/%s\n",
                                paths[i], flagsets[f], (unsigned long long)resolves[r], got, strerror(got_err),
                                want, strerror(want_err));
                        mismatches++;
                    }
                    if (want >= 0) close((int)want);
                }
                if (got >= 0) close(got);
            }
        }
    }
    ASSERT_EQ(mismatches, 0, "the emulation must answer like the kernel's openat2");

    /* without the kernel: the cases tar relies on */
    int fd = cortex_openat2_walk(dfd, "d/f", O_RDONLY, 0, 0x08);
    ASSERT_TRUE(fd >= 0, "a file beneath");
    close(fd);
    errno = 0;
    ASSERT_EQ(cortex_openat2_walk(dfd, "../out", O_RDONLY, 0, 0x08), -1, ".. out of the scope");
    ASSERT_EQ(errno, EXDEV, "EXDEV for leaving the scope");
    errno = 0;
    ASSERT_EQ(cortex_openat2_walk(dfd, "up", O_RDONLY, 0, 0x08), -1, "symlink out of the scope");
    ASSERT_EQ(errno, EXDEV, "EXDEV for a link leaving the scope");
    fd = cortex_openat2_walk(dfd, "new", O_WRONLY | O_CREAT | O_EXCL, 0600, 0x08);
    ASSERT_TRUE(fd >= 0, "O_CREAT beneath");
    close(fd);
    fd = cortex_openat2_walk(dfd, "rel", O_RDONLY, 0, 0x08);
    ASSERT_TRUE(fd >= 0, "a relative link that stays beneath");
    close(fd);

    /* creation: "name/" and O_EXCL on a (dangling) symlink fail as the kernel's do, creating nothing */
    snprintf(p, sizeof(p), "%s/in/dang", base); symlink("d/nothing", p);
    errno = 0;
    ASSERT_EQ(cortex_openat2_walk(dfd, "nf/", O_WRONLY | O_CREAT, 0600, 0x08), -1, "O_CREAT of name/");
    ASSERT_EQ(errno, EISDIR, "EISDIR for O_CREAT of name/");
    errno = 0;
    ASSERT_EQ(cortex_openat2_walk(dfd, "dang", O_WRONLY | O_CREAT | O_EXCL, 0600, 0x08), -1, "O_EXCL on a symlink");
    ASSERT_EQ(errno, EEXIST, "EEXIST for O_EXCL on a symlink");
    snprintf(p, sizeof(p), "%s/in/d/nothing", base);
    ASSERT_TRUE(access(p, F_OK) != 0, "O_EXCL did not create the link's target");
    if (have_kernel) {
        errno = 0;
        ASSERT_EQ(raw_openat2(dfd, "nf/", O_WRONLY | O_CREAT, 0x08), -1, "kernel: O_CREAT of name/");
        ASSERT_EQ(errno, EISDIR, "kernel: EISDIR");
        errno = 0;
        ASSERT_EQ(raw_openat2(dfd, "dang", O_WRONLY | O_CREAT | O_EXCL, 0x08), -1, "kernel: O_EXCL on a symlink");
        ASSERT_EQ(errno, EEXIST, "kernel: EEXIST");
    }
    /* flags the walk cannot check are not accepted */
    errno = 0;
    ASSERT_EQ(cortex_openat2_walk(dfd, "d/f", O_RDONLY, 0, 0x08 | 0x01), -1, "RESOLVE_NO_XDEV");
    ASSERT_EQ(errno, ENOSYS, "ENOSYS for RESOLVE_NO_XDEV");
    /* deeper than the descriptors kept on the stack */
    {
        char deep[PATH_MAX];
        size_t n = 0;
        snprintf(p, sizeof(p), "%s/in", base);
        int cur = open(p, O_PATH | O_DIRECTORY);
        for (int i = 0; i < 300 && cur >= 0; i++) {
            mkdirat(cur, "a", 0755);
            int next = openat(cur, "a", O_PATH | O_DIRECTORY);
            close(cur);
            cur = next;
            deep[n++] = 'a';
            deep[n++] = '/';
        }
        if (cur >= 0) close(cur);
        deep[n] = '\0';
        fd = cortex_openat2_walk(dfd, deep, O_PATH | O_DIRECTORY, 0, 0x08);
        ASSERT_TRUE(fd >= 0, "300 directories deep");
        if (fd >= 0) close(fd);
    }

    close(dfd);
    rm_rf(base);
}

int main(void) {
    test_root_alias();
    test_openat2_walk();
    test_tar_path_helpers();
    test_symlink_containment();
    test_pax_header_parsing();
    test_extract_tar_end_to_end();
    test_extract_zstd_tar();
    test_check_elf_dynamic();
    test_find_dynamic_linker();
    test_nss_fallback_semantics();
    test_sigsys_and_close_fds();
    test_hardlink_emulation_and_st_nlink();
    test_emulated_hardlink_groups();
    test_emulated_hardlink_original_removed();
    test_emulated_hardlinks_shared();
    test_close_ranges_keep_translator_files();
    test_app_files_owned_by_root();
    test_ids_and_owners();
    test_listening_port_report();
    test_dns_helpers();
    test_runpath_reaches_ld_so();
    test_ld_so_conf();
    test_static_syscall_patching();
    test_absolutize_exec_path();
    test_rewrite_path_matches_reference();
    test_path_helpers();
    test_readlink_result_may_change();
    test_readlink_of_fd_links();
    test_postprocess_readlink_matches_reference();
    test_copy_cstr();
    test_spawn_in_pty();
    test_exec_probe();
    test_exec_argv();
    test_find_dynamic_linker_for_machine();
    test_spawn_attr_without_resetids();
    test_sigsys_arm32_legacy();

    if (g_tests_failed > 0) {
        fprintf(stderr, "FAILED: %d/%d assertions failed\n", g_tests_failed, g_tests_run);
        return 1;
    }
    printf("PASSED: all %d assertions succeeded\n", g_tests_run);
    return 0;
}
