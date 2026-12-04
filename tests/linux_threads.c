#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <unistd.h>

static int word, fd, answer;
static _Atomic int entered;
static pid_t parent_pid, parent_tid;

static long futex(int op, int value, const struct timespec *timeout, unsigned mask)
{
    return syscall(SYS_futex, &word, op | FUTEX_PRIVATE_FLAG, value, timeout, NULL, mask);
}

static void *worker(void *unused)
{
    (void)unused;
    if (getpid() != parent_pid || syscall(SYS_gettid) == parent_tid || close(fd))
        return NULL;
    atomic_store(&entered, 1);
    if (futex(FUTEX_WAIT_BITSET, 0, NULL, 4))
        return NULL;
    answer = 42;
    return &answer;
}

int main(void)
{
    struct rlimit limits;
    struct utsname identity;
    if (uname(&identity) || !identity.machine[0] || getrlimit(RLIMIT_NOFILE, &limits) ||
        limits.rlim_cur < 3 || limits.rlim_cur > limits.rlim_max)
        return 1;
    struct timespec timeout = {.tv_nsec = 1000000};
    if (futex(FUTEX_WAIT, 1, NULL, 0) != -1 || errno != EAGAIN ||
        futex(FUTEX_WAIT, 0, &timeout, 0) != -1 || errno != ETIMEDOUT ||
        futex(FUTEX_WAIT_BITSET, 0, NULL, 0) != -1 || errno != EINVAL)
        return 2;
    struct timespec past = {0};
    if (futex(FUTEX_WAIT_BITSET, 0, &past, 1) != -1 || errno != ETIMEDOUT)
        return 3;
    parent_pid = getpid();
    parent_tid = syscall(SYS_gettid);
    fd = open("/dev/null", O_RDONLY);
    pthread_t thread;
    if (fd < 0 || pthread_create(&thread, NULL, worker, NULL))
        return 4;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        if (atomic_load(&entered)) {
            if (futex(FUTEX_WAKE_BITSET, 1, NULL, 2) != 0)
                return 5;
            long woken = futex(FUTEX_WAKE_BITSET, 1, NULL, 4);
            if (woken == 1)
                break;
            if (woken < 0)
                return 6;
        }
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec - start.tv_sec > 5)
            return 7;
        sched_yield();
    }
    void *result;
    if (pthread_join(thread, &result) || result != &answer || answer != 42 ||
        fcntl(fd, F_GETFD) != -1 || errno != EBADF)
        return 8;
    puts("Linux pthread and futex checks passed.");
    return 0;
}
