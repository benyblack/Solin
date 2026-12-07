#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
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

static volatile sig_atomic_t sigpipe_count;

static void count_sigpipe(int signal)
{
    assert(signal == SIGPIPE);
    ++sigpipe_count;
}

static void check_socketpair(void)
{
    int pair[2];
    assert(socketpair(AF_INET, SOCK_STREAM, 0, pair) == -1 && errno == EOPNOTSUPP);
    assert(socketpair(AF_UNIX, SOCK_STREAM, IPPROTO_TCP, pair) == -1 && errno == EPROTONOSUPPORT);
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair) == 0);
    for (unsigned end = 0; end < 2; ++end) {
        assert(fcntl(pair[end], F_GETFD) == FD_CLOEXEC);
        assert((fcntl(pair[end], F_GETFL) & (O_ACCMODE | O_NONBLOCK)) == (O_RDWR | O_NONBLOCK));
    }

    int queue = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event interest = {.events = EPOLLIN, .data.u64 = 0x1234};
    assert(queue >= 0);
    assert(epoll_ctl(queue, EPOLL_CTL_ADD, pair[0], &interest) == 0);
    check_ready(queue, 0);
    char byte;
    assert(read(pair[0], &byte, 1) == -1 && errno == EAGAIN);
    assert(write(pair[0], "a", 1) == 1 && send(pair[1], "b", 1, MSG_NOSIGNAL) == 1);
    struct pollfd watch = {.fd = pair[0], .events = POLLIN};
    assert(poll(&watch, 1, 0) == 1 && watch.revents == POLLIN);
    check_ready(queue, 1);
    assert(recv(pair[0], &byte, 1, MSG_PEEK) == 1 && byte == 'b');
    assert(read(pair[0], &byte, 1) == 1 && byte == 'b');
    check_ready(queue, 0);
    assert(close(queue) == 0);
    int copy = dup(pair[0]);
    assert(copy >= 0 && close(pair[0]) == 0);
    assert(poll(&watch, 1, 0) == 1 && watch.revents == POLLNVAL);
    watch.fd = pair[1];
    assert(poll(&watch, 1, 0) == 1 && watch.revents == POLLIN);
    assert(close(copy) == 0);
    assert(poll(&watch, 1, 0) == 1 && (watch.revents & (POLLIN | POLLHUP)) == (POLLIN | POLLHUP));
    assert(read(pair[1], &byte, 1) == 1 && byte == 'a');
    assert(read(pair[1], &byte, 1) == 0);
    assert(signal(SIGPIPE, count_sigpipe) != SIG_ERR);
    assert(send(pair[1], "c", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE && sigpipe_count == 0);
    assert(write(pair[1], "c", 1) == -1 && errno == EPIPE && sigpipe_count == 1);
    assert(signal(SIGPIPE, SIG_DFL) != SIG_ERR);
    assert(close(pair[1]) == 0);

    for (unsigned i = 0; i < 16; ++i) {
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
        assert(close(pair[1]) == 0 && close(pair[0]) == 0);
    }
}

int main(void)
{
    check_socketpair();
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
