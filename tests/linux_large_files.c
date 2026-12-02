#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expression) do { \
    if (!(expression)) { \
        fprintf(stderr, "line %d: %s (errno %d)\n", __LINE__, #expression, errno); \
        _exit(1); \
    } \
} while (0)

enum { MIB = 1024 * 1024, EDGE = 2 * MIB, LARGE_SIZE = 8 * MIB };
static const char large_path[] = "large-data", held_path[] = "held-data";

static void check_bytes(int fd, off_t offset, const char *expected, size_t size)
{
    char buffer[16];
    CHECK(size <= sizeof(buffer));
    CHECK(pread(fd, buffer, size, offset) == (ssize_t)size);
    CHECK(!memcmp(buffer, expected, size));
}

static void check_large(int fd)
{
    struct stat status;
    CHECK(fstat(fd, &status) == 0 && status.st_size == LARGE_SIZE);
    check_bytes(fd, 0, "start", 5);
    check_bytes(fd, MIB, "\0\0\0\0", 4);
    check_bytes(fd, EDGE - 4, "left:right", 10);
    check_bytes(fd, 3 * MIB, "\0\0\0\0", 4);
    check_bytes(fd, LARGE_SIZE - 4, "\0\0\0Z", 4);
}

static struct flock write_lock(off_t offset)
{
    return (struct flock){.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = offset, .l_len = 8};
}

static void check_lock(int fd, off_t offset, pid_t owner)
{
    struct flock range = write_lock(offset);
    CHECK(fcntl(fd, F_GETLK, &range) == 0);
    if (owner)
        CHECK(range.l_type == F_WRLCK && range.l_pid == owner && range.l_start == offset && range.l_len == 8);
    else
        CHECK(range.l_type == F_UNLCK);
}

static void check_fork_locks(int fd)
{
    struct flock range = write_lock(EDGE);
    CHECK(fcntl(fd, F_SETLK, &range) == 0);
    int ready[2], release[2];
    CHECK(pipe(ready) == 0 && pipe(release) == 0);
    pid_t parent = getpid();
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        close(ready[0]);
        close(release[1]);
        check_lock(fd, EDGE, parent);
        CHECK(close(fd) == 0);
        fd = open(large_path, O_RDWR);
        CHECK(fd >= 0);
        CHECK(fcntl(fd, F_SETLK, &range) == -1 && errno == EAGAIN);
        range = write_lock(EDGE + 8);
        CHECK(fcntl(fd, F_SETLK, &range) == 0);
        CHECK(write(ready[1], "1", 1) == 1);
        char byte;
        CHECK(read(release[0], &byte, 1) == 1);
        check_lock(fd, EDGE, 0);
        _exit(0);
    }
    close(ready[1]);
    close(release[0]);
    char byte;
    CHECK(read(ready[0], &byte, 1) == 1);
    check_lock(fd, EDGE + 8, child);
    close(ready[0]);
    /* Closing any descriptor of the file releases the caller's record locks. */
    int duplicate = dup(fd);
    CHECK(duplicate >= 0 && close(duplicate) == 0);
    CHECK(write(release[1], "1", 1) == 1);
    close(release[1]);
    int status;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    check_lock(fd, EDGE + 8, 0);
}

static void check_unlinked(void)
{
    int old = open(held_path, O_RDWR | O_CREAT | O_EXCL, 0600);
    CHECK(old >= 0);
    CHECK(pwrite(old, "original", 8, EDGE) == 8);
    CHECK(unlink(held_path) == 0);
    int replacement = open(held_path, O_RDWR | O_CREAT | O_EXCL, 0600);
    CHECK(replacement >= 0);
    struct stat prior, next;
    CHECK(fstat(old, &prior) == 0 && fstat(replacement, &next) == 0 && prior.st_ino != next.st_ino);
    CHECK(pwrite(replacement, "fresh", 5, EDGE) == 5);
    check_bytes(old, EDGE, "original", 8);
    CHECK(pwrite(old, "T", 1, 3 * MIB) == 1);
    CHECK(ftruncate(old, EDGE + 3) == 0 && ftruncate(old, 3 * MIB + 1) == 0);
    check_bytes(old, EDGE, "ori\0\0\0\0\0", 8);
    check_bytes(old, 3 * MIB, "\0", 1);
    check_bytes(replacement, EDGE, "fresh", 5);
    CHECK(close(old) == 0 && close(replacement) == 0);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    if (!strcmp(argv[1], "write")) {
        int fd = open(large_path, O_RDWR | O_CREAT | O_EXCL, 0600);
        CHECK(fd >= 0 && write(fd, "start", 5) == 5);
        CHECK(pwrite(fd, "left:right", 10, EDGE - 4) == 10);
        CHECK(ftruncate(fd, EDGE - 2) == 0 && ftruncate(fd, EDGE + 6) == 0);
        check_bytes(fd, EDGE - 4, "le\0\0\0\0\0\0\0\0", 10);
        CHECK(pwrite(fd, "left:right", 10, EDGE - 4) == 10);
        CHECK(ftruncate(fd, LARGE_SIZE) == 0 && pwrite(fd, "Z", 1, LARGE_SIZE - 1) == 1);
        CHECK(lseek(fd, 0, SEEK_CUR) == 5 && fsync(fd) == 0);
        check_large(fd);
        CHECK(lseek(fd, 0, SEEK_CUR) == 5);
        check_fork_locks(fd);
        CHECK(close(fd) == 0);
        check_unlinked();
    } else if (!strcmp(argv[1], "read")) {
        int fd = open(large_path, O_RDONLY);
        CHECK(fd >= 0);
        check_large(fd);
        CHECK(close(fd) == 0);
        fd = open(held_path, O_RDONLY);
        CHECK(fd >= 0);
        check_bytes(fd, EDGE, "fresh", 5);
        CHECK(close(fd) == 0);
    } else {
        int fd = open(large_path, O_RDWR);
        CHECK(fd >= 0);
        struct flock range = write_lock(EDGE);
        if (!strcmp(argv[1], "hold")) {
            CHECK(fcntl(fd, F_SETLK, &range) == 0);
            CHECK(write(STDOUT_FILENO, "holding\n", 8) == 8);
            sleep(60);
            return 0;
        }
        if (!strcmp(argv[1], "locked"))
            CHECK(fcntl(fd, F_SETLK, &range) == -1 && errno == EAGAIN);
        else
            CHECK(!strcmp(argv[1], "free") && fcntl(fd, F_SETLK, &range) == 0);
    }
    puts("Large file and lock checks passed.");
    return 0;
}
