#ifndef SOLIN_IPV4_ABI_H
#define SOLIN_IPV4_ABI_H

#define SOLIN_SYS_IPV4_CONFIGURE 38
#define SOLIN_SYS_IPV4_STATUS 39
#define SOLIN_SYS_IPV4_PING 40

#define SOLIN_PING_DEFAULT_MS 1000
#define SOLIN_PING_MAX_MS 5000

#ifndef __ASSEMBLER__
#include <stdint.h>

/* IPv4 addresses are numeric values, with the first octet in the high byte. */
struct solin_ipv4_config {
    uint32_t address, mask, gateway;
    uint8_t mac[6];
    uint8_t present, configured;
};
#endif

#endif
