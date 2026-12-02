#include "stream.h"

static void print_mac(const uint8_t mac[6])
{
    const char digits[] = "0123456789abcdef";
    char text[18];
    for (unsigned i = 0; i < 6; ++i) {
        text[i * 3] = digits[mac[i] >> 4];
        text[i * 3 + 1] = digits[mac[i] & 15];
        text[i * 3 + 2] = ':';
    }
    text[17] = '\n';
    write_all(1, text, sizeof(text));
}

static void print_column(const char *label, uint64_t value)
{
    char text[20];
    char *end = text + sizeof(text);
    char *start = format_unsigned(end, value);
    write_string(1, label);
    write_all(1, start, end - start);
}

int main(void)
{
    struct solin_netdev_stats stats;
    if (netdev_get_stats(&stats) < 0) {
        write_string(2, "netstat: cannot read interface statistics.\n");
        return 1;
    }
    if (!stats.present) {
        write_string(1, "eth0 unavailable\n");
        return 0;
    }
    write_string(1, stats.ready ? "eth0 up mac " : "eth0 failed mac ");
    print_mac(stats.mac);
    print_column("rx packets ", stats.rx_packets);
    print_column(" bytes ", stats.rx_bytes);
    print_column(" dropped ", stats.rx_dropped);
    write_string(1, "\n");
    print_column("tx packets ", stats.tx_packets);
    print_column(" bytes ", stats.tx_bytes);
    print_column(" errors ", stats.tx_errors);
    write_string(1, "\n");
    return stats.ready ? 0 : 1;
}
