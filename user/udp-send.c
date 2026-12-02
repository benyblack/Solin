#include "udp-tools.h"
#include "ipv4_text.h"

int main(int argc, char **argv)
{
    struct solin_sockaddr_in peer = {SOLIN_AF_INET, 0, 0};
    int from_file = argc == 5 && argv[3][0] == '-' && argv[3][1] == 'f' && !argv[3][2];
    if ((argc != 4 && !from_file) || !parse_ipv4(argv[1], &peer.address) || !peer.address ||
        !udp_parse_port(argv[2], &peer.port)) {
        print("Usage: udp-send IPv4 port MESSAGE | udp-send IPv4 port -f FILE\n");
        return 1;
    }

    char file[SOLIN_UDP_MAX_PAYLOAD];
    const char *data = argv[3];
    long count = 0;
    if (from_file) {
        count = file_read(argv[4], file, sizeof(file));
        if (count < 0) {
            print_file_error(count);
            return 1;
        }
        data = file;
    } else {
        while (data[count])
            ++count;
    }
    if (count > SOLIN_UDP_MAX_PAYLOAD) {
        print("udp-send payload exceeds the IPv4 datagram limit.\n");
        return 1;
    }

    long fd = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, SOLIN_IPPROTO_UDP);
    if (fd < 0 || sendto(fd, data, count, &peer) != count) {
        print("udp-send could not send the datagram.\n");
        return 1;
    }

    char echo[SOLIN_UDP_MAX_PAYLOAD];
    struct solin_sockaddr_in sender;
    long received = recvfrom(fd, echo, sizeof(echo), &sender);
    if (received != count || sender.address != peer.address || sender.port != peer.port) {
        print("udp-send received an unexpected reply.\n");
        return 1;
    }
    for (long i = 0; i < count; ++i)
        if (echo[i] != data[i]) {
            print("udp-send reply differs from the payload.\n");
            return 1;
        }
    print("UDP echo matched.\n");
    return 0;
}
