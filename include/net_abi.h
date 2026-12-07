#ifndef SOLIN_NET_ABI_H
#define SOLIN_NET_ABI_H

#include "netdev_abi.h"

#define SOLIN_SYS_SOCKET   41
#define SOLIN_SYS_BIND     42
#define SOLIN_SYS_SENDTO   43
#define SOLIN_SYS_RECVFROM 44
#define SOLIN_SYS_LISTEN   45
#define SOLIN_SYS_ACCEPT   46
#define SOLIN_SYS_CONNECT  47
#define SOLIN_SYS_RECVFROM_TIMEOUT 48
#define SOLIN_SYS_DHCP_CLIENT_PID 49

#define SOLIN_AF_INET 2
#define SOLIN_SOCK_STREAM 1
#define SOLIN_SOCK_DGRAM 2
#define SOLIN_IPPROTO_TCP 6
#define SOLIN_IPPROTO_UDP 17
/* DHCP client socket mode. On the wire its protocol is ordinary UDP. */
#define SOLIN_IPPROTO_DHCP 256
#define SOLIN_INADDR_ANY 0
#define SOLIN_INADDR_LOOPBACK 0x7f000001
#define SOLIN_UDP_MAX_PAYLOAD 1472

#ifndef __ASSEMBLER__
#include <stdint.h>

/* All fields use host byte order. 10.0.2.15 is represented by 0x0a00020f. */
struct solin_sockaddr_in {
    uint16_t family, port;
    uint32_t address;
};

enum solin_socket_error {
    SOLIN_NET_UNREACHABLE = -40,
    SOLIN_NET_ADDRESS_IN_USE = -41,
    SOLIN_NET_NOT_SOCKET = -42,
    SOLIN_NET_DOWN = -43,
    SOLIN_NET_NO_BUFFERS = -44,
    SOLIN_NET_AGAIN = -45,
    SOLIN_NET_ADDRESS_NOT_AVAILABLE = -46,
    SOLIN_NET_NOT_BOUND = -47,
    SOLIN_NET_CONNECTION_REFUSED = -48,
    SOLIN_NET_CONNECTION_RESET = -49,
    SOLIN_NET_NOT_CONNECTED = -50,
    SOLIN_NET_ALREADY_CONNECTED = -51,
};
#endif

#endif
