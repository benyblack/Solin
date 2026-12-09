#ifndef SOLIN_KERNEL_TCP_H
#define SOLIN_KERNEL_TCP_H

#include "net_abi.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct tcp_socket;

enum {
    TCP_SOCKET_COUNT = 16,
    TCP_RECEIVE_MAX = 64 * 1024,
    TCP_SEND_MAX = 32 * 1024,
};

void tcp_init_buffers(void *receive, unsigned receive_bytes, void *send, unsigned send_bytes);
struct tcp_socket *tcp_open(void);
void tcp_close(struct tcp_socket *socket);
long tcp_bind(struct tcp_socket *socket, const struct solin_sockaddr_in *local);
void tcp_set_reuse_address(struct tcp_socket *socket, bool enabled);
bool tcp_reuse_address(const struct tcp_socket *socket);
long tcp_listen(struct tcp_socket *socket, unsigned backlog);
long tcp_connect(struct tcp_socket *socket, const struct solin_sockaddr_in *peer);
long tcp_accept(struct tcp_socket *socket, struct tcp_socket **accepted,
                struct solin_sockaddr_in *peer);
long tcp_read(struct tcp_socket *socket, void *buffer, size_t count, bool peek);
long tcp_write(struct tcp_socket *socket, const void *buffer, size_t count);
bool tcp_ready(const struct tcp_socket *socket, bool writing);
bool tcp_connect_ready(const struct tcp_socket *socket);
bool tcp_listens_on(const struct tcp_socket *socket, unsigned port);
bool tcp_accept_ready(const struct tcp_socket *socket);
enum {
    TCP_EVENT_READ = 1, TCP_EVENT_WRITE = 2, TCP_EVENT_ERROR = 4,
    TCP_EVENT_HANGUP = 8, TCP_EVENT_PEER_FIN = 16,
};
unsigned tcp_events(const struct tcp_socket *socket);
long tcp_take_error(struct tcp_socket *socket);
long tcp_address(const struct tcp_socket *socket, bool peer, struct solin_sockaddr_in *address);

void tcp_receive(uint32_t source, uint32_t destination, const uint8_t *payload, unsigned bytes);
void tcp_poll(void);
void tcp_network_changed(void);

#endif
