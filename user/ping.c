#include "dns.h"
#include "ipv4_abi.h"

static bool parse_timeout(const char *text, unsigned *timeout)
{
    unsigned value = 0;
    while (*text >= '0' && *text <= '9') {
        value = value * 10 + (*text++ - '0');
        if (value > SOLIN_PING_MAX_MS)
            return false;
    }
    if (*text || !value)
        return false;
    *timeout = value;
    return true;
}

int main(int argc, char **argv)
{
    uint32_t destination;
    unsigned timeout = SOLIN_PING_DEFAULT_MS;
    if ((argc != 2 && argc != 3) ||
        (argc == 3 && !parse_timeout(argv[2], &timeout))) {
        write_string(2, "Usage: ping HOST [TIMEOUT_MS]\n");
        return 1;
    }

    enum dns_result resolved = dns_resolve_ipv4(argv[1], &destination);
    if (resolved != DNS_OK) {
        dns_print_error("ping", resolved);
        return 1;
    }

    long result = solin_ipv4_ping(destination, timeout);
    if (!result)
        return !write_string(1, "Reply from ") || !write_ipv4(1, destination) || !write_string(1, "\n");
    switch (result) {
    case SOLIN_NET_TIMED_OUT:
        write_string(2, "Timed out waiting for ");
        write_ipv4(2, destination);
        write_string(2, "\n");
        break;
    case SOLIN_NET_NO_DEVICE:
        write_string(2, "No network interface.\n");
        break;
    case SOLIN_NET_DOWN:
        write_string(2, "IPv4 unconfigured.\n");
        break;
    case SOLIN_NET_UNREACHABLE:
        write_string(2, "No route to destination.\n");
        break;
    case SOLIN_NET_INVALID:
        write_string(2, "Invalid IPv4 destination or timeout.\n");
        break;
    default:
        write_string(2, "Ping failed.\n");
        break;
    }
    return 1;
}
