#include <brunos/fs.h>
#include <brunos/syscall.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int fail(const char *msg, int64_t got, int64_t exp) {
    printf("[USER] fs_test: FAIL %s (got=%ld expected=%ld)\n", msg, got, exp);
    return 1;
}

static uint64_t xorshift64(uint64_t *state) {
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

static void to_hex(const uint8_t *in, size_t len, char *out) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2]     = digits[(in[i] >> 4) & 0xFu];
        out[i * 2 + 1] = digits[in[i] & 0xFu];
    }
    out[len * 2] = '\0';
}

static int test_initrd(void) {
    struct vfs_stat st;
    int64_t r = stat("/initrd/README.txt", &st);
    if (r != 0) return fail("stat README.txt", r, 0);
    if (st.type != VFS_TYPE_FILE || (st.flags & VFS_STAT_READONLY) == 0 || st.size == 0) {
        return fail("README.txt stat fields", (int64_t)st.type, VFS_TYPE_FILE);
    }

    int64_t fd = open("/initrd/README.txt", O_RDONLY);
    if (fd < 3) return fail("open README.txt", fd, 3);

    char buf[128];
    int64_t n = read((int)fd, buf, sizeof(buf) - 1);
    if (n != (int64_t)st.size) return fail("read README.txt", n, (int64_t)st.size);
    buf[n] = '\0';
    if (strncmp(buf, "Welcome to BrunOS 64!", 21) != 0) {
        return fail("README.txt content", 0, 1);
    }

    /* Test seek inside initrd file. */
    int64_t pos = lseek((int)fd, 11, SEEK_SET);
    if (pos != 11) return fail("lseek README SET", pos, 11);
    char word[10];
    n = read((int)fd, word, 9);
    if (n != 9 || memcmp(word, "BrunOS 64", 9) != 0) {
        return fail("seek+read README", n, 9);
    }
    if (lseek((int)fd, -5, SEEK_SET) != -BRUNOS_EINVAL) {
        return fail("negative seek initrd", 0, -BRUNOS_EINVAL);
    }
    if (close((int)fd) != 0) return fail("close README", -1, 0);

    /* Test readdir on /initrd and /initrd/etc. */
    int64_t dfd = open("/initrd", O_RDONLY);
    if (dfd < 3) return fail("open /initrd dir", dfd, 3);
    int found_readme = 0, found_etc = 0, found_tests = 0, found_wad = 0;
    struct vfs_dirent ent;
    while ((r = readdir((int)dfd, &ent)) == 1) {
        if (strcmp(ent.name, "README.txt") == 0) found_readme = 1;
        else if (strcmp(ent.name, "etc") == 0) found_etc = 1;
        else if (strcmp(ent.name, "tests") == 0) found_tests = 1;
        else if (strcmp(ent.name, "DOOM.WAD") == 0) found_wad = 1;
    }
    if (r != 0) return fail("readdir /initrd eof", r, 0);
    close((int)dfd);
    if (!found_readme || !found_etc || !found_tests || !found_wad) {
        return fail("/initrd missing expected entries", 0, 1);
    }

    dfd = open("/initrd/etc", O_RDONLY);
    if (dfd < 3) return fail("open /initrd/etc", dfd, 3);
    int found_motd = 0;
    while ((r = readdir((int)dfd, &ent)) == 1) {
        if (strcmp(ent.name, "motd.txt") == 0) found_motd = 1;
    }
    close((int)dfd);
    if (!found_motd) return fail("/initrd/etc missing motd.txt", 0, 1);

    /* Read-only enforcement. */
    if ((r = open("/initrd/README.txt", O_WRONLY)) != -BRUNOS_EROFS) {
        return fail("open initrd O_WRONLY", r, -BRUNOS_EROFS);
    }
    if ((r = open("/initrd/new.txt", O_CREAT | O_RDWR)) != -BRUNOS_EROFS) {
        return fail("open initrd O_CREAT", r, -BRUNOS_EROFS);
    }
    if ((r = mkdir("/initrd/sub")) != -BRUNOS_EROFS) {
        return fail("mkdir initrd", r, -BRUNOS_EROFS);
    }
    if ((r = unlink("/initrd/README.txt")) != -BRUNOS_EROFS) {
        return fail("unlink initrd", r, -BRUNOS_EROFS);
    }
    if ((r = sys_rename("/initrd/README.txt", "/initrd/README2.txt")) != -BRUNOS_EROFS) {
        return fail("rename initrd", r, -BRUNOS_EROFS);
    }

    return 0;
}

static int test_ramfs(void) {
    int64_t r;
    if ((r = mkdir("/tmp")) != 0) return fail("mkdir /tmp", r, 0);
    if ((r = mkdir("/tmp")) != -BRUNOS_EEXIST) return fail("mkdir /tmp dup", r, -BRUNOS_EEXIST);
    if ((r = mkdir("/tmp/dir_a")) != 0) return fail("mkdir /tmp/dir_a", r, 0);
    if ((r = mkdir("/tmp/dir_b")) != 0) return fail("mkdir /tmp/dir_b", r, 0);

    int64_t fd = open("/tmp/dir_a/note.txt", O_CREAT | O_RDWR);
    if (fd < 3) return fail("create note.txt", fd, 3);

    const char s1[] = "HelloRAMFS";
    if ((r = write((int)fd, s1, 10)) != 10) return fail("write s1", r, 10);

    /* Seek past EOF and write -> zero-filled gap. */
    if ((r = lseek((int)fd, 4, SEEK_CUR)) != 14) return fail("seek CUR +4", r, 14);
    if ((r = write((int)fd, "END", 3)) != 3) return fail("write END", r, 3);
    if ((r = lseek((int)fd, 0, SEEK_END)) != 17) return fail("seek END", r, 17);
    if ((r = lseek((int)fd, 0, SEEK_SET)) != 0) return fail("seek SET 0", r, 0);

    char buf[32];
    if ((r = read((int)fd, buf, sizeof(buf))) != 17) return fail("read note.txt", r, 17);
    const char exp[17] = { 'H','e','l','l','o','R','A','M','F','S', 0,0,0,0, 'E','N','D' };
    if (memcmp(buf, exp, 17) != 0) return fail("zero-fill gap mismatch", 0, 1);
    close((int)fd);

    /* O_APPEND test. */
    fd = open("/tmp/dir_a/note.txt", O_WRONLY | O_APPEND);
    if (fd < 3) return fail("open O_APPEND", fd, 3);
    if ((r = write((int)fd, "!", 1)) != 1) return fail("append write", r, 1);
    close((int)fd);

    struct vfs_stat st;
    if ((r = stat("/tmp/dir_a/note.txt", &st)) != 0 || st.size != 18) {
        return fail("stat after append", (int64_t)st.size, 18);
    }

    /* Non-empty directory unlink must fail with -ENOTEMPTY. */
    if ((r = unlink("/tmp/dir_a")) != -BRUNOS_ENOTEMPTY) {
        return fail("unlink non-empty dir", r, -BRUNOS_ENOTEMPTY);
    }

    /* Cross-dir rename inside RAMFS. */
    if ((r = rename("/tmp/dir_a/note.txt", "/tmp/dir_b/moved.txt")) != 0) {
        return fail("rename across dirs", r, 0);
    }
    if ((r = stat("/tmp/dir_a/note.txt", &st)) != -BRUNOS_ENOENT) {
        return fail("old path still exists", r, -BRUNOS_ENOENT);
    }

    /* O_TRUNC test. */
    fd = open("/tmp/dir_b/moved.txt", O_RDWR | O_TRUNC);
    if (fd < 3) return fail("open O_TRUNC", fd, 3);
    if ((r = stat("/tmp/dir_b/moved.txt", &st)) != 0 || st.size != 0) {
        close((int)fd);
        return fail("stat after trunc", (int64_t)st.size, 0);
    }
    close((int)fd);

    /* readdir on /tmp/dir_b. */
    int64_t dfd = open("/tmp/dir_b", O_RDONLY);
    if (dfd < 3) return fail("open /tmp/dir_b", dfd, 3);
    struct vfs_dirent ent;
    int seen = 0;
    while ((r = readdir((int)dfd, &ent)) == 1) {
        if (strcmp(ent.name, "moved.txt") == 0) seen = 1;
    }
    close((int)dfd);
    if (!seen) return fail("readdir missing moved.txt", 0, 1);

    /* Clean up moved file and dirs (we leave /tmp for fd_leak_crash). */
    if ((r = unlink("/tmp/dir_b/moved.txt")) != 0) return fail("unlink moved.txt", r, 0);
    if ((r = unlink("/tmp/dir_a")) != 0) return fail("unlink dir_a", r, 0);
    if ((r = unlink("/tmp/dir_b")) != 0) return fail("unlink dir_b", r, 0);
    return 0;
}

static int test_invalid_paths_and_fds(void) {
    struct vfs_stat st;
    struct vfs_dirent ent;
    char buf[16];
    int64_t r;

    if ((r = open(NULL, O_RDONLY)) != -BRUNOS_EFAULT) return fail("open NULL", r, -BRUNOS_EFAULT);
    if ((r = open((const char *)0xFFFFFFFF80000000ULL, O_RDONLY)) != -BRUNOS_EFAULT) {
        return fail("open kernel ptr", r, -BRUNOS_EFAULT);
    }
    if ((r = open("", O_RDONLY)) != -BRUNOS_ENOENT) return fail("open empty", r, -BRUNOS_ENOENT);
    if ((r = open("rel/path", O_RDONLY)) != -BRUNOS_EINVAL) return fail("open relative", r, -BRUNOS_EINVAL);
    if ((r = open("/nonexistent", O_RDONLY)) != -BRUNOS_ENOENT) return fail("open nonexistent", r, -BRUNOS_ENOENT);
    if ((r = open("/initrd/README.txt/", O_RDONLY)) != -BRUNOS_ENOTDIR) return fail("open file trailing slash", r, -BRUNOS_ENOTDIR);
    if ((r = stat("/initrd/../nonexistent", &st)) != -BRUNOS_ENOENT) return fail("stat dotdot nonexistent", r, -BRUNOS_ENOENT);
    if ((r = stat("/initrd/README.txt", (struct vfs_stat *)0xFFFFFFFF80000000ULL)) != -BRUNOS_EFAULT) {
        return fail("stat bad out ptr", r, -BRUNOS_EFAULT);
    }
    if ((r = unlink("/")) != -BRUNOS_EBUSY) return fail("unlink /", r, -BRUNOS_EBUSY);
    if ((r = unlink("/initrd")) != -BRUNOS_EBUSY) return fail("unlink /initrd", r, -BRUNOS_EBUSY);
    if ((r = sys_rename("/initrd/README.txt", "/tmp/x")) != -BRUNOS_EXDEV) {
        return fail("rename cross-mount", r, -BRUNOS_EXDEV);
    }
    if ((r = read(99, buf, sizeof(buf))) != -BRUNOS_EBADF) return fail("read bad fd", r, -BRUNOS_EBADF);
    if ((r = close(99)) != -BRUNOS_EBADF) return fail("close bad fd", r, -BRUNOS_EBADF);
    if ((r = close(1)) != -BRUNOS_EBADF) return fail("close stdout", r, -BRUNOS_EBADF);

    int64_t dfd = open("/initrd", O_RDONLY);
    if (dfd < 3) return fail("open dir for bad ops", dfd, 3);
    if ((r = read((int)dfd, buf, sizeof(buf))) != -BRUNOS_EISDIR) return fail("read dir fd", r, -BRUNOS_EISDIR);
    if ((r = write((int)dfd, buf, 1)) != -BRUNOS_EISDIR) return fail("write dir fd", r, -BRUNOS_EISDIR);
    close((int)dfd);

    int64_t ffd = open("/initrd/README.txt", O_RDONLY);
    if (ffd < 3) return fail("open file for readdir", ffd, 3);
    if ((r = readdir((int)ffd, &ent)) != -BRUNOS_ENOTDIR) return fail("readdir file fd", r, -BRUNOS_ENOTDIR);
    close((int)ffd);

    int wst = 0;
    if ((r = waitpid(999999ULL, &wst)) != -BRUNOS_ECHILD) return fail("wait bogus pid", r, -BRUNOS_ECHILD);
    if ((r = spawn("/initrd/README.txt", NULL)) != -BRUNOS_ENOEXEC) return fail("spawn non-ELF", r, -BRUNOS_ENOEXEC);
    if ((r = spawn("/nonexistent.elf", NULL)) != -BRUNOS_ENOENT) return fail("spawn nonexistent", r, -BRUNOS_ENOENT);

    return 0;
}

static int test_spawn_and_autoclose(void) {
    const char *args[5] = { "argv_echo", "hello", "brunos64", "--count=42", NULL };
    int64_t pid = spawn("/initrd/tests/argv_echo.elf", args);
    if (pid < 0) return fail("spawn argv_echo", pid, 0);

    int st = -1;
    int64_t wr = waitpid((uint64_t)pid, &st);
    if (wr != pid || st != 42) return fail("wait argv_echo status", st, 42);

    int64_t cpid = spawn("/initrd/tests/fd_leak_crash.elf", NULL);
    if (cpid < 0) return fail("spawn fd_leak_crash", cpid, 0);

    int cst = 0;
    int64_t cwr = waitpid((uint64_t)cpid, &cst);
    if (cwr != cpid || cst != -128) return fail("wait fd_leak_crash status", cst, -128);

    /* Ensure the file unlinked while open in fd_leak_crash is gone. */
    struct vfs_stat fst;
    if (stat("/tmp/crash_open.txt", &fst) != -BRUNOS_ENOENT) {
        return fail("crash_open.txt still present", 0, -BRUNOS_ENOENT);
    }
    return 0;
}

static int test_doom_wad(void) {
    struct vfs_stat st;
    int64_t r = stat("/initrd/DOOM.WAD", &st);
    if (r != 0) return fail("stat DOOM.WAD", r, 0);
    if (st.type != VFS_TYPE_FILE || (st.flags & VFS_STAT_READONLY) == 0 || st.size < 1000000ULL) {
        return fail("DOOM.WAD stat invalid", (int64_t)st.size, 1000000);
    }

    int64_t fd = open("/initrd/DOOM.WAD", O_RDONLY);
    if (fd < 3) return fail("open DOOM.WAD", fd, 3);

    uint8_t magic[4];
    if ((r = read((int)fd, magic, 4)) != 4) return fail("read WAD magic", r, 4);
    if (memcmp(magic, "IWAD", 4) != 0) return fail("WAD magic mismatch", 0, 1);

    if ((r = lseek((int)fd, 0, SEEK_END)) != (int64_t)st.size) {
        return fail("WAD SEEK_END", r, (int64_t)st.size);
    }
    if ((r = lseek((int)fd, -16, SEEK_CUR)) != (int64_t)(st.size - 16)) {
        return fail("WAD SEEK_CUR -16", r, (int64_t)(st.size - 16));
    }
    if ((r = lseek((int)fd, -1, SEEK_SET)) != -BRUNOS_EINVAL) {
        return fail("WAD negative seek", r, -BRUNOS_EINVAL);
    }

    uint64_t rng = 0x9E3779B97F4A7C15ULL;
    uint64_t fnv = 14695981039346656037ULL;
    uint8_t buf[64];
    char hex[130];

    for (uint32_t i = 0; i < 64; i++) {
        uint64_t v = xorshift64(&rng);
        size_t len;
        uint64_t off;
        if (i == 0) {
            off = 0;
            len = 16;
        } else if (i == 1) {
            off = st.size - 16;
            len = 16;
        } else {
            len = (size_t)(16u + (v % 49u));
            off = v % (st.size - len + 1ULL);
        }

        int64_t pos = lseek((int)fd, (int64_t)off, SEEK_SET);
        if (pos != (int64_t)off) {
            close((int)fd);
            return fail("WAD random seek", pos, (int64_t)off);
        }
        int64_t n = read((int)fd, buf, len);
        if (n != (int64_t)len) {
            close((int)fd);
            return fail("WAD random read", n, (int64_t)len);
        }

        for (size_t j = 0; j < len; j++) {
            fnv ^= (uint64_t)buf[j];
            fnv *= 1099511628211ULL;
        }

        if (i < 16) {
            to_hex(buf, len, hex);
            printf("[WAD_SAMPLE] off=%lu len=%lu hex=%s\n", off, (uint64_t)len, hex);
        }
    }

    close((int)fd);
    printf("[WAD_CHECK] size=%lu samples=64 fnv64=0x%016lx\n", st.size, fnv);
    return 0;
}

int main(void) {
    if (test_initrd() != 0) return 1;
    if (test_ramfs() != 0) return 2;
    if (test_invalid_paths_and_fds() != 0) return 3;
    if (test_spawn_and_autoclose() != 0) return 4;
    if (test_doom_wad() != 0) return 5;

    /* Remove temporary /tmp directory so RAMFS returns cleanly to empty state. */
    if (unlink("/tmp") != 0) {
        return fail("final unlink /tmp", -1, 0);
    }

    printf("[USER] fs_test (pid=%lu): initrd, RAMFS, invalid paths, spawn/wait, auto-close, DOOM.WAD OK\n",
           getpid());
    return 0;
}
