#include "socket-tools.h"
#include "stream.h"
#include "tcp-tools.h"

static bool echo_line(int fd)
{
    char line[TCP_ECHO_LINE_MAX];
    unsigned used = 0;
    while (used < sizeof(line)) {
        long count = fd_read(fd, line + used, sizeof(line) - used);
        if (count <= 0)
            return count == 0 && !used;
        unsigned end = used + count;
        while (used < end) {
            if (line[used++] == '\n')
                return write_all(fd, line, used);
        }
    }
    return false;
}

int main(int argc, char **argv)
{
    struct solin_sockaddr_in local = {SOLIN_AF_INET, 9000, SOLIN_INADDR_ANY};
    if (argc > 2 || (argc == 2 && !socket_parse_port(argv[1], &local.port))) {
        print("Usage: tcp-echo [port]\n");
        return 1;
    }

    long listener = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
    if (listener < 0 || bind(listener, &local) < 0 || listen(listener, 4) < 0) {
        print("tcp-echo could not listen on the port.\n");
        return 1;
    }
    print("TCP echo server ready.\n");
    for (;;) {
        long fd = accept(listener, (void *)0);
        if (fd < 0) {
            print("tcp-echo could not accept a connection.\n");
            return 1;
        }
        bool echoed = echo_line(fd);
        fd_close(fd);
        if (!echoed)
            print("tcp-echo could not echo a complete line.\n");
    }
}
