#ifndef SOLIN_NETDEV_ABI_H
#define SOLIN_NETDEV_ABI_H

#define SOLIN_SYS_NETDEV_STATS 35
#define SOLIN_SYS_ETHER_HELLO_SEND 36
#define SOLIN_SYS_ETHER_HELLO_RECEIVE 37

#ifndef __ASSEMBLER__
#include <stdint.h>

enum solin_net_error {
    SOLIN_NET_NO_DEVICE = -1,
    SOLIN_NET_INVALID = -2,
    SOLIN_NET_TIMED_OUT = -3,
    SOLIN_NET_TOO_BIG = -4,
    SOLIN_NET_IO = -5
};

enum { SOLIN_ETH_HEADER = 14, SOLIN_ETH_FRAME_MAX = 1514 };

#define SOLIN_ETHER_HELLO "hello from Solin"
#define SOLIN_ETHER_HELLO_SIZE (sizeof(SOLIN_ETHER_HELLO) - 1)

struct solin_netdev_stats {
    uint64_t rx_packets, rx_bytes, rx_dropped;
    uint64_t tx_packets, tx_bytes, tx_errors;
    uint8_t mac[6];
    uint8_t present, ready;
};
#endif

#endif
