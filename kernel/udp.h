#ifndef SOLIN_KERNEL_UDP_H
#define SOLIN_KERNEL_UDP_H

#include "net_abi.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct udp_socket;

struct udp_socket *udp_open(bool dhcp);
void udp_close(struct udp_socket *socket);
long udp_bind(struct udp_socket *socket, const struct solin_sockaddr_in *local);
long udp_send(struct udp_socket *socket, const void *buffer, size_t count,
              const struct solin_sockaddr_in *peer);
long udp_read(struct udp_socket *socket, void *buffer, size_t count,
              struct solin_sockaddr_in *peer);
bool udp_is_dhcp_client(const struct udp_socket *socket);
bool udp_ready(const struct udp_socket *socket);
void udp_receive(uint32_t source, uint32_t destination, const uint8_t *payload, unsigned bytes);

#endif
