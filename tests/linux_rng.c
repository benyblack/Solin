/* Exercise getrandom and AT_RANDOM without a C runtime. */
#include <asm/stat.h>
#include <asm/unistd.h>
#include <elf.h>
#include <errno.h>
#include <linux/fcntl.h>
#include <linux/random.h>
#include <stddef.h>
#include <stdint.h>

__asm__(".global _start\n"
        "_start:\n"
        "mov x0, sp\n"
        "b check_random\n");

static long syscall3(long number, long a, long b, long c)
{
    register long x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c;
    register long x8 __asm__("x8") = number;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static long random_bytes(void *buffer, size_t count, unsigned flags)
{
    return syscall3(__NR_getrandom, (long)buffer, count, flags);
}

static void write_line(const char *text)
{
    size_t length = 0;
    while (text[length])
        ++length;
    syscall3(__NR_write, 1, (long)text, length);
}

static _Noreturn void exit_process(int status)
{
    syscall3(__NR_exit, status, 0, 0);
    for (;;) {}
}

static void require(int ok, const char *reason)
{
    if (!ok) {
        write_line(reason);
        exit_process(1);
    }
}

static int differ(const uint8_t *a, const uint8_t *b, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        if (a[i] != b[i])
            return 1;
    return 0;
}

void check_random(const uintptr_t *stack)
{
    enum { SAMPLE_BYTES = 16, REQUEST_BYTES = 512 };
    static const uint8_t zero[SAMPLE_BYTES];
    const uintptr_t *entries = stack + stack[0] + 2;
    while (*entries++) {} /* Skip envp and its null terminator. */
    const uint8_t *startup = NULL;
    for (; entries[0] != AT_NULL; entries += 2)
        if (entries[0] == AT_RANDOM)
            startup = (const uint8_t *)entries[1];
    require(startup && differ(startup, zero, sizeof(zero)), "AT_RANDOM missing bytes\n");

    static uint8_t large[REQUEST_BYTES];
    uint8_t first[SAMPLE_BYTES], second[SAMPLE_BYTES];
    require(random_bytes(first, sizeof(first), 0) == sizeof(first), "first read failed\n");
    require(random_bytes(second, sizeof(second), GRND_RANDOM) == sizeof(second), "second read failed\n");
    require(differ(first, second, sizeof(first)) && differ(first, startup, sizeof(first)),
            "random bytes repeated\n");
    long count = random_bytes(large, sizeof(large), GRND_INSECURE);
    require(count >= SAMPLE_BYTES && count < REQUEST_BYTES, "expected a short read\n");
    require(differ(large, zero, sizeof(zero)) && large[count] == 0, "short read wrote wrong range\n");

    count = random_bytes(first, sizeof(first), GRND_NONBLOCK);
    require((count > 0 && count <= SAMPLE_BYTES) || count == -EAGAIN, "nonblocking read failed\n");
    require(random_bytes(NULL, 0, 0) == 0 && random_bytes(NULL, 1, 0) == -EFAULT,
            "invalid buffers were mishandled\n");
    require(random_bytes(first, 1, 0x80000000u) == -EINVAL &&
            random_bytes(first, 1, GRND_RANDOM | GRND_INSECURE) == -EINVAL, "invalid flags were accepted\n");

    struct stat status;
    long fd = syscall3(__NR_openat, AT_FDCWD, (long)"/dev/urandom", O_RDONLY);
    require(fd >= 0 && syscall3(__NR_fstat, fd, (long)&status, 0) == 0 &&
            (status.st_mode & 0170000) == 0020000 && status.st_rdev == (1 << 8 | 9),
            "/dev/urandom device metadata failed\n");
    require(syscall3(__NR_read, fd, (long)first, sizeof(first)) == sizeof(first) &&
            syscall3(__NR_read, fd, (long)second, sizeof(second)) == sizeof(second) &&
            differ(first, second, sizeof(first)), "/dev/urandom read failed\n");
    syscall3(__NR_close, fd, 0, 0);

    write_line("Linux random bytes and startup entropy passed.\n");
    exit_process(0);
}
