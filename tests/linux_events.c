#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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

static void pass_write_end(int socket_fd, int send_fd)
{
    char bytes[] = "XY";
    struct iovec vec[2] = {{bytes, 1}, {bytes + 1, 1}};
    union { struct cmsghdr align; char data[CMSG_SPACE(sizeof(int))]; } control = {0};
    struct msghdr m = {.msg_iov = vec, .msg_iovlen = 2,
                       .msg_control = control.data, .msg_controllen = sizeof(control.data)};
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &send_fd, sizeof(int));
    assert(sendmsg(socket_fd, &m, MSG_NOSIGNAL) == 2);
}

static void check_descriptor_passing(void)
{
    int s[2], p[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0 && pipe(p) == 0);
    pass_write_end(s[0], p[1]);
    close(p[1]);  /* The message owns the last reference. */
    char bytes[2] = {0};
    struct iovec v[2] = {{bytes, 1}, {bytes + 1, 1}};
    union { struct cmsghdr align; char data[CMSG_SPACE(sizeof(int))]; } control;
    struct msghdr m = {.msg_iov = v, .msg_iovlen = 2, .msg_control = control.data,
                       .msg_controllen = sizeof(control.data)};
    assert(recvmsg(s[1], &m, MSG_CMSG_CLOEXEC) == 2 && !memcmp(bytes, "XY", 2));
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    assert(c && c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS &&
           c->cmsg_len == CMSG_LEN(sizeof(int)));
    int received;
    memcpy(&received, CMSG_DATA(c), sizeof(int));
    assert(fcntl(received, F_GETFD) == FD_CLOEXEC);
    assert(write(received, "!", 1) == 1 && read(p[0], bytes, 1) == 1 && bytes[0] == '!');
    pass_write_end(s[0], received);
    close(received);
    m.msg_controllen = 0;
    assert(recvmsg(s[1], &m, 0) == 2 && (m.msg_flags & MSG_CTRUNC));
    assert(read(p[0], bytes, 1) == 0);
    close(p[0]);
    /* Closing a receiving socket also releases any undispatched rights. */
    assert(pipe(p) == 0);
    pass_write_end(s[0], p[1]);
    close(p[1]); close(s[1]);
    assert(read(p[0], bytes, 1) == 0);
    close(p[0]); close(s[0]);
}

static void check_named_socket(void)
{
    const struct sockaddr_un original = {.sun_family = AF_UNIX, .sun_path = "/events-socket"};
    const struct sockaddr_un moved = {.sun_family = AF_UNIX, .sun_path = "/events-socket-moved"};
    const struct sockaddr *address = (const struct sockaddr *)&original;
    int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    int client = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(listener >= 0 && client >= 0);
    assert(connect(client, address, sizeof(original)) == -1 && errno == ENOENT);
    mode_t previous_mask = umask(0027);
    assert(bind(listener, address, sizeof(original)) == 0);
    umask(previous_mask);
    assert(bind(client, address, sizeof(original)) == -1 && errno == EADDRINUSE);
    struct stat status;
    assert(stat(original.sun_path, &status) == 0 && S_ISSOCK(status.st_mode));
    assert((status.st_mode & 0777) == 0750 && status.st_uid == geteuid() && status.st_gid == getegid());
    assert(chmod(original.sun_path, 0600) == 0);
    assert(connect(client, address, sizeof(original)) == -1 && errno == ECONNREFUSED);
    assert(listen(listener, 2) == 0);
    assert(accept(listener, NULL, NULL) == -1 && errno == EAGAIN);

    assert(rename(original.sun_path, moved.sun_path) == 0);
    assert(connect(client, address, sizeof(original)) == -1 && errno == ENOENT);
    assert(connect(client, (const struct sockaddr *)&moved, sizeof(moved)) == 0);
    struct pollfd poller = {.fd = listener, .events = POLLIN};
    assert(poll(&poller, 1, 0) == 1 && poller.revents == POLLIN);
    struct sockaddr_un peer;
    socklen_t size = sizeof(peer);
    int accepted = accept4(listener, (struct sockaddr *)&peer, &size, SOCK_NONBLOCK | SOCK_CLOEXEC);
    assert(accepted >= 0 && peer.sun_family == AF_UNIX && size == sizeof(peer.sun_family));
    assert(fcntl(accepted, F_GETFD) == FD_CLOEXEC);
    assert((fcntl(accepted, F_GETFL) & O_NONBLOCK) != 0);
    struct ucred credentials;
    size = sizeof(credentials);
    assert(getsockopt(accepted, SOL_SOCKET, SO_PEERCRED, &credentials, &size) == 0);
    assert(size == sizeof(credentials) && credentials.pid == getpid() &&
           credentials.uid == geteuid() && credentials.gid == getegid());
    size = sizeof(peer);
    assert(getpeername(client, (struct sockaddr *)&peer, &size) == 0);
    assert(peer.sun_family == AF_UNIX && !strcmp(peer.sun_path, original.sun_path));

    assert(unlink(moved.sun_path) == 0);
    int replacement = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(replacement >= 0 && bind(replacement, address, sizeof(original)) == 0);
    assert(close(listener) == 0);
    assert(listen(replacement, 1) == 0);
    int second_client = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(second_client >= 0 && connect(second_client, address, sizeof(original)) == 0);
    int second_accepted = accept(replacement, NULL, NULL);
    assert(second_accepted >= 0);
    assert(close(second_accepted) == 0 && close(second_client) == 0 && close(replacement) == 0);
    char byte;
    assert(write(client, "s", 1) == 1 && read(accepted, &byte, 1) == 1 && byte == 's');
    assert(close(client) == 0 && close(accepted) == 0);
    assert(stat(original.sun_path, &status) == 0 && S_ISSOCK(status.st_mode));
    client = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(client >= 0 && connect(client, address, sizeof(original)) == -1 && errno == ECONNREFUSED);
    assert(close(client) == 0 && unlink(original.sun_path) == 0);
}

static void check_flock(void)
{
    const char *path = "/events-lock";
    int first = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    int second = open(path, O_RDWR);
    assert(first >= 0 && second >= 0);
    assert(flock(first, LOCK_EX | LOCK_NB) == 0);
    assert(flock(second, LOCK_SH | LOCK_NB) == -1 && errno == EWOULDBLOCK);
    int copy = dup(first);
    assert(copy >= 0 && close(first) == 0);
    assert(flock(second, LOCK_EX | LOCK_NB) == -1 && errno == EWOULDBLOCK);
    assert(close(copy) == 0 && flock(second, LOCK_EX | LOCK_NB) == 0);
    assert(close(second) == 0 && unlink(path) == 0);
}

int main(void)
{
    check_socketpair();
    check_descriptor_passing();
    check_named_socket();
    check_flock();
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
