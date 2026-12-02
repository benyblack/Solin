#ifndef SOLIN_NETDEV_H
#define SOLIN_NETDEV_H

#include "netdev_abi.h"
#include <stdbool.h>

bool netdev_init(void);
bool netdev_present(void);
bool netdev_mac(uint8_t mac[6]);
void netdev_stats(struct solin_netdev_stats *stats);
void netdev_poll(void);
/* Frames omit the FCS. Returns the queued byte count or a network error. */
int netdev_send(const void *frame, unsigned bytes);

int ether_hello_send(void);
/* Returns the payload byte count, zero when empty, or a network error. */
int ether_hello_receive(char *message, unsigned capacity);

#endif
