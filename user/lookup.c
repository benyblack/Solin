#include "dns.h"

int main(int argc, char **argv)
{
    if (argc != 2) {
        write_string(2, "Usage: lookup HOST\n");
        return 1;
    }
    uint32_t address;
    enum dns_result result = dns_resolve_ipv4(argv[1], &address);
    if (result != DNS_OK) {
        dns_print_error("lookup", result);
        return 1;
    }
    return !write_ipv4(1, address) || !write_string(1, "\n");
}
