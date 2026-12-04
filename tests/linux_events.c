#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

static void check_ready(int queue, int expected)
{
    struct epoll_event event;
    assert(epoll_wait(queue, &event, 1, 0) == expected);
    if (expected) {
        assert(event.events == EPOLLIN);
        assert(event.data.u64 == 0x1234);
    }
}

int main(void)
{
    int queue = epoll_create1(EPOLL_CLOEXEC);
    int fd = eventfd(0, EFD_NONBLOCK);
    assert(queue >= 0 && fd >= 0);
    struct epoll_event watch = {.events = EPOLLIN | EPOLLET, .data.u64 = 0x1234};
    assert(epoll_ctl(queue, EPOLL_CTL_ADD, fd, &watch) == 0);
    check_ready(queue, 0);
    assert(eventfd_write(fd, 2) == 0);
    check_ready(queue, 1);
    check_ready(queue, 0);
    eventfd_t value;
    assert(eventfd_read(fd, &value) == 0 && value == 2);
    assert(eventfd_read(fd, &value) == -1 && errno == EAGAIN);
    assert(eventfd_write(fd, 1) == 0);
    check_ready(queue, 1);

    watch.events = EPOLLIN | EPOLLONESHOT;
    assert(epoll_ctl(queue, EPOLL_CTL_MOD, fd, &watch) == 0);
    check_ready(queue, 1);
    check_ready(queue, 0);
    assert(epoll_ctl(queue, EPOLL_CTL_MOD, fd, &watch) == 0);
    check_ready(queue, 1);

    watch.events = EPOLLIN;
    assert(epoll_ctl(queue, EPOLL_CTL_MOD, fd, &watch) == 0);
    int copy = dup(fd);
    assert(copy >= 0 && close(fd) == 0);
    check_ready(queue, 1);
    assert(close(copy) == 0);
    check_ready(queue, 0);
    assert(close(queue) == 0);
    puts("Linux event readiness checks passed.");
    return 0;
}
