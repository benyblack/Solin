#include "socket-tools.h"
#include "ipv4_text.h"
#include "tcp-tools.h"

int main(int argc, char **argv)
{
    struct solin_sockaddr_in peer = {SOLIN_AF_INET, 0, 0};
    if (argc != 4 || !parse_ipv4(argv[1], &peer.address) || !peer.address ||
        !socket_parse_port(argv[2], &peer.port)) {
        print("Usage: tcp-send IPv4 port MESSAGE\n");
        return 1;
    }

    char line[TCP_ECHO_LINE_MAX];
    unsigned size = 0;
    while (argv[3][size] && argv[3][size] != '\n' && size < sizeof(line) - 1) {
        line[size] = argv[3][size];
        ++size;
    }
    if (argv[3][size]) {
        print("tcp-send expects a single message of at most 1023 bytes.\n");
        return 1;
    }
    line[size++] = '\n';

    long fd = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
    if (fd < 0 || connect(fd, &peer) < 0) {
        print("tcp-send could not connect.\n");
        return 1;
    }
    if (!write_all(fd, line, size)) {
        print("tcp-send could not send the message.\n");
        return 1;
    }

    unsigned matched = 0;
    for (;;) {
        char reply[256];
        long count = fd_read(fd, reply, sizeof(reply));
        if (!count && matched == size)
            break;
        if (count <= 0 || (unsigned long)count > size - matched) {
            print("tcp-send received an unexpected reply.\n");
            return 1;
        }
        for (long i = 0; i < count; ++i) {
            if (reply[i] != line[matched++]) {
                print("tcp-send reply differs from the payload.\n");
                return 1;
            }
        }
    }
    fd_close(fd);
    print("TCP echo matched.\n");
    return 0;
}
