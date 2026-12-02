#include "ipv4_text.h"
#include "ipv4_abi.h"
#include "netdev_abi.h"

static bool write_mac(const uint8_t mac[6])
{
    static const char digits[] = "0123456789abcdef";
    char text[17];
    for (unsigned i = 0; i < 6; ++i) {
        text[i * 3] = digits[mac[i] >> 4];
        text[i * 3 + 1] = digits[mac[i] & 15];
        if (i < 5)
            text[i * 3 + 2] = ':';
    }
    return write_all(1, text, sizeof(text));
}

static int show_status(void)
{
    struct solin_ipv4_config config;
    if (solin_ipv4_status(&config) < 0)
        return 1;
    if (!config.present)
        return !write_string(1, "No network interface.\n");
    if (!write_string(1, "eth0  mac ") || !write_mac(config.mac) || !write_string(1, "\n"))
        return 1;
    if (!config.configured)
        return !write_string(1, "  IPv4 unconfigured\n");
    return !write_string(1, "  inet ") || !write_ipv4(1, config.address) ||
           !write_string(1, "  netmask ") || !write_ipv4(1, config.mask) ||
           !write_string(1, "  gateway ") || !write_ipv4(1, config.gateway) ||
           !write_string(1, "\n");
}

int main(int argc, char **argv)
{
    if (argc == 1)
        return show_status();

    uint32_t address = 0, mask = 0, gateway = 0;
    bool down = argc == 2 && argv[1][0] == 'd' && argv[1][1] == 'o' &&
                argv[1][2] == 'w' && argv[1][3] == 'n' && argv[1][4] == '\0';
    if (!down && ((argc != 3 && argc != 4) || !parse_ipv4(argv[1], &address) ||
                  !parse_ipv4(argv[2], &mask) || (argc == 4 && !parse_ipv4(argv[3], &gateway)) ||
                  !address || !mask)) {
        write_string(2, "Usage: ifconfig [down | ADDRESS NETMASK [GATEWAY]]\n");
        return 1;
    }

    long result = solin_ipv4_configure(address, mask, gateway);
    if (result < 0) {
        write_string(2, result == SOLIN_NET_NO_DEVICE ? "No network interface.\n" :
                     "Invalid IPv4 address, netmask or gateway.\n");
        return 1;
    }
    return show_status();
}
