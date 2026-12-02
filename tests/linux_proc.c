/* Exercise Solin's Linux procfs through raw AArch64 system calls. */
#include <asm/stat.h>
#include <asm/unistd.h>
#include <errno.h>
#include <linux/fcntl.h>
#include <stddef.h>
#include <stdint.h>

static long syscall4(long number, long a, long b, long c, long d)
{
    register long x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d, x8 __asm__("x8") = number;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory");
    return x0;
}

static long openat(int fd, const char *path, int flags)
{
    return syscall4(__NR_openat, fd, (long)path, flags, 0600);
}

static void write_line(const char *text)
{
    size_t length = 0;
    while (text[length])
        ++length;
    syscall4(__NR_write, 1, (long)text, length, 0);
}

static _Noreturn void exit_process(int status)
{
    syscall4(__NR_exit, status, 0, 0, 0);
    for (;;) {}
}

static void require(int ok, const char *reason)
{
    if (!ok) {
        write_line(reason);
        exit_process(1);
    }
}

static const char *pid_name(char name[24], unsigned long pid)
{
    char *start = &name[23];
    *start = 0;
    do {
        *--start = '0' + pid % 10;
        pid /= 10;
    } while (pid);
    return start;
}

static int matches(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static int scan(int dir, const char *name, int expected_type)
{
    _Alignas(8) char buffer[96];
    for (;;) {
        long bytes = syscall4(__NR_getdents64, dir, (long)buffer, sizeof(buffer), 0);
        require(bytes >= 0, "getdents64 failed\n");
        if (!bytes)
            return 0;
        for (long pos = 0; pos < bytes;) {
            struct {
                uint64_t ino, off;
                uint16_t reclen;
                uint8_t type;
                char name[];
            } *entry = (void *)(buffer + pos);
            if (matches(name, entry->name))
                return entry->type == expected_type;
            pos += entry->reclen;
        }
    }
}

static void check_dev_null(void)
{
    struct stat status;
    char byte = 'x';
    long dir = openat(AT_FDCWD, "/dev", O_DIRECTORY);
    require(dir >= 0 && scan(dir, "null", 2), "missing null character device\n");
    long fd = openat(dir, "null", O_RDWR);
    require(fd >= 0 && syscall4(__NR_fstat, fd, (long)&status, 0, 0) == 0 &&
            (status.st_mode & 0170000) == 0020000 && status.st_rdev == 0x103,
            "wrong /dev/null type or device number\n");
    require(syscall4(__NR_write, fd, (long)&byte, 1, 0) == 1 &&
            syscall4(__NR_lseek, fd, 40, 0, 0) == 0 &&
            syscall4(__NR_read, fd, (long)&byte, 1, 0) == 0, "/dev/null I/O failed\n");
    syscall4(__NR_close, fd, 0, 0, 0);
    fd = openat(dir, "null", O_RDONLY);
    require(syscall4(__NR_write, fd, (long)&byte, 1, 0) == -EBADF, "read-only null writable\n");
    syscall4(__NR_close, fd, 0, 0, 0);
    fd = openat(dir, "null", O_WRONLY);
    require(syscall4(__NR_read, fd, (long)&byte, 1, 0) == -EBADF, "write-only null readable\n");
    syscall4(__NR_close, fd, 0, 0, 0);
    syscall4(__NR_close, dir, 0, 0, 0);
}

static void check_stale_pid(int root)
{
    const int sigchld = 17;
    long child = syscall4(__NR_clone, sigchld, 0, 0, 0);
    require(child >= 0, "clone failed\n");
    if (!child)
        exit_process(0);

    char name[24], byte;
    const char *pid = pid_name(name, child);
    long dir = openat(root, pid, O_DIRECTORY), file = openat(dir, "stat", O_RDONLY);
    require(dir >= 0 && file >= 0, "child proc entries missing before reaping\n");
    require(syscall4(__NR_wait4, child, 0, 0, 0) == child, "wait4 failed\n");
    require(openat(root, pid, O_DIRECTORY) == -ENOENT &&
            openat(dir, "stat", O_RDONLY) == -ENOENT &&
            syscall4(__NR_read, file, (long)&byte, 1, 0) == -ENOENT,
            "reaped process remained accessible through procfs\n");
}

void _start(void)
{
    check_dev_null();
    enum { DT_DIR = 4, DT_LINK = 10, DIR_MODE = 0040555, LINK_MODE = 0120777 };
    char name[24], first, second, reread[2], link[24];
    const char *pid = pid_name(name, syscall4(__NR_getpid, 0, 0, 0, 0));
    long root = openat(AT_FDCWD, "/./proc//", O_DIRECTORY | O_NOFOLLOW);
    require(root >= 0, "opening proc root failed\n");
    long parent = openat(root, "..", O_DIRECTORY);
    require(parent >= 0 && scan(parent, "proc", DT_DIR), "root mount missing\n");
    syscall4(__NR_close, parent, 0, 0, 0);

    struct stat status;
    require(syscall4(__NR_fstat, root, (long)&status, 0, 0) == 0 && status.st_mode == DIR_MODE,
            "invalid proc root stat\n");
    require(syscall4(__NR_getdents64, root, (long)&first, 1, 0) == -EINVAL,
            "small getdents64 buffer accepted\n");
    require(scan(root, pid, DT_DIR), "live PID absent from proc root\n");
    require(syscall4(__NR_lseek, root, 0, 0, 0) == 0 && scan(root, "self", DT_LINK),
            "proc root seek or self dirent failed\n");
    require(syscall4(__NR_newfstatat, root, (long)"self", (long)&status, AT_SYMLINK_NOFOLLOW) == 0 &&
            status.st_mode == LINK_MODE &&
            syscall4(__NR_newfstatat, root, (long)"self", (long)&status, 0) == 0 &&
            status.st_mode == DIR_MODE && openat(root, "self", O_NOFOLLOW) == -ELOOP,
            "proc symlink follow flags failed\n");
    require(syscall4(__NR_faccessat, root, (long)"self/status", 4, 0) == 0 &&
            syscall4(__NR_faccessat, root, (long)"self/status", 2, 0) == -EROFS &&
            openat(root, "self/status", O_WRONLY) == -EROFS &&
            openat(root, "uncreated", O_CREAT) == -EROFS &&
            syscall4(__NR_mkdirat, root, (long)"new-directory", 0700, 0) == -EROFS,
            "proc access or read-only enforcement failed\n");

    long proc = openat(root, pid, O_DIRECTORY | O_NOFOLLOW);
    require(proc >= 0, "opening PID dir relative to proc root failed\n");
    long task = openat(proc, "task", O_DIRECTORY | O_NOFOLLOW);
    require(task >= 0 && scan(task, pid, DT_DIR), "task TID directory listing failed\n");
    syscall4(__NR_close, task, 0, 0, 0);
    require(syscall4(__NR_readlinkat, proc, (long)"exe", (long)link, sizeof(link)) > 1 && link[0] == '/',
            "proc executable readlink failed\n");
    require(syscall4(__NR_newfstatat, proc, (long)"exe", (long)&status, 0) == 0 &&
            (status.st_mode & 0170000) == 0100000, "proc executable link resolve failed\n");
    const char *too_many_links = "/proc/self/cwd/proc/self/cwd/proc/self/cwd"
                                 "/proc/self/cwd/proc/self/cwd/proc/self/cwd"
                                 "/proc/self/cwd/proc/self/cwd/proc/self/cwd";
    require(openat(AT_FDCWD, too_many_links, O_DIRECTORY) == -ELOOP, "proc link traversal limit failed\n");

    long file = openat(proc, "stat", O_RDONLY), dup = syscall4(__NR_dup, file, 0, 0, 0);
    require(dup >= 0 && syscall4(__NR_read, file, (long)&first, 1, 0) == 1 &&
            syscall4(__NR_read, dup, (long)&second, 1, 0) == 1 &&
            syscall4(__NR_pread64, dup, (long)reread, 2, 0) == 2 &&
            reread[0] == first && reread[1] == second && first == *pid &&
            syscall4(__NR_lseek, dup, 0, 1, 0) == 2, "proc shared read offset failed\n");
    require(syscall4(__NR_read, proc, (long)&first, 1, 0) == -EISDIR, "proc directory read succeeded\n");
    check_stale_pid(root);
    write_line("Proc descriptor checks passed.\n");
    exit_process(0);
}
