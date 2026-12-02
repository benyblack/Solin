#include "udp-tools.h"

int main(int argc, char **argv)
{
    struct solin_sockaddr_in local = {SOLIN_AF_INET, 9000, SOLIN_INADDR_ANY};
    if (argc > 2 || (argc == 2 && !udp_parse_port(argv[1], &local.port))) {
        print("Usage: udp-echo [port]\n");
        return 1;
    }

    long fd = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, SOLIN_IPPROTO_UDP);
    if (fd < 0 || bind(fd, &local) < 0) {
        print("udp-echo could not bind the socket.\n");
        return 1;
    }
    print("UDP echo server ready.\n");
    for (;;) {
        char buffer[SOLIN_UDP_MAX_PAYLOAD];
        struct solin_sockaddr_in peer;
        long count = recvfrom(fd, buffer, sizeof(buffer), &peer);
        if (count < 0) {
            print("udp-echo could not receive a datagram.\n");
            return 1;
        }
        if (sendto(fd, buffer, count, &peer) != count)
            print("udp-echo could not send a reply.\n");
    }
}
