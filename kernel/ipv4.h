#ifndef SOLIN_IPV4_H
#define SOLIN_IPV4_H

#include <stdbool.h>
#include <stdint.h>
#include "ipv4_abi.h"

#define IPV4_PAYLOAD_MAX 1480
#define IPV4_PROTOCOL_UDP 17

struct ipv4_ping_state {
    uint64_t deadline, cookie;
    uint32_t destination, generation;
    bool sent, received;
};

int ipv4_configure(uint32_t address, uint32_t mask, uint32_t gateway);
void ipv4_status(struct solin_ipv4_config *out);
uint32_t ipv4_address(void);
bool ipv4_is_configured(void);
int ipv4_route(uint32_t destination, uint32_t *hop);
void ipv4_poll_local(void);
bool ipv4_receive(const void *frame, unsigned bytes);
/* Returns SOLIN_NET_AGAIN while waiting for the next hop's ARP reply. */
int ipv4_dhcp_broadcast(const void *payload, unsigned bytes);
int ipv4_send(uint32_t destination, uint8_t protocol, const void *payload, unsigned bytes);

/* State is zero-initialized by the caller and cancelled when its process exits. */
int ipv4_ping_step(uint32_t destination, unsigned timeout_ms, struct ipv4_ping_state *state);
bool ipv4_ping_ready(const struct ipv4_ping_state *state);
void ipv4_ping_cancel(struct ipv4_ping_state *state);

#endif
