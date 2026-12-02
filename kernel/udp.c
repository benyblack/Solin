#include "udp.h"
#include "fd.h"
#include "ipv4.h"
#include "solin.h"
#include <string.h>

enum {
    SOCKET_COUNT = 16,
    RECEIVE_DEPTH = 4,
    SEND_DEPTH = 2,
    UDP_HEADER_BYTES = 8,
    EPHEMERAL_FIRST = 49152,
    EPHEMERAL_LAST = 65535,
};

_Static_assert(UDP_HEADER_BYTES + SOLIN_UDP_MAX_PAYLOAD == IPV4_PAYLOAD_MAX, "UDP datagram size");
_Static_assert(SOLIN_IPPROTO_UDP == IPV4_PROTOCOL_UDP, "UDP IPv4 protocol number");

struct datagram {
    struct solin_sockaddr_in peer;
    unsigned size;
    uint8_t data[SOLIN_UDP_MAX_PAYLOAD];
};

struct udp_socket {
    bool used, dhcp;
    uint16_t port;
    uint32_t address;
    struct solin_sockaddr_in peer;
    unsigned head, queued;
    struct datagram queue[RECEIVE_DEPTH];
    unsigned send_head, send_queued;
    uint64_t send_deadline;
    struct datagram send_queue[SEND_DEPTH];
};

static struct udp_socket sockets[SOCKET_COUNT];
static unsigned next_port = EPHEMERAL_FIRST;

static unsigned read16(const uint8_t *bytes)
{
    return ((unsigned)bytes[0] << 8) | bytes[1];
}

static void write16(uint8_t *bytes, unsigned value)
{
    bytes[0] = value >> 8;
    bytes[1] = value;
}

static unsigned udp_checksum(uint32_t source, uint32_t destination,
                             const uint8_t *packet, unsigned bytes)
{
    unsigned sum = (source >> 16) + (source & 0xffff) +
                   (destination >> 16) + (destination & 0xffff) +
                   SOLIN_IPPROTO_UDP + bytes;
    unsigned i;
    for (i = 0; i + 1 < bytes; i += 2)
        sum += read16(packet + i);
    if (i < bytes)
        sum += (unsigned)packet[i] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return ~sum & 0xffff;
}

struct udp_socket *udp_open(bool dhcp)
{
    for (unsigned i = 0; i < SOCKET_COUNT; ++i) {
        struct udp_socket *socket = &sockets[i];
        if (!socket->used) {
            socket->used = true;
            socket->dhcp = dhcp;
            socket->address = SOLIN_INADDR_ANY;
            socket->port = 0;
            socket->peer = (struct solin_sockaddr_in){0};
            socket->head = socket->queued = 0;
            socket->send_head = socket->send_queued = 0;
            return socket;
        }
    }
    return NULL;
}

void udp_close(struct udp_socket *socket)
{
    socket->used = false;
}

static struct udp_socket *bound_socket(unsigned port)
{
    for (unsigned i = 0; i < SOCKET_COUNT; ++i)
        if (sockets[i].used && sockets[i].port == port)
            return &sockets[i];
    return NULL;
}

static unsigned ephemeral_port(void)
{
    /* Each socket can reserve one port, so there is always a free port within
       at most SOCKET_COUNT + 1 consecutive candidates. */
    for (;;) {
        unsigned port = next_port;
        next_port = port == EPHEMERAL_LAST ? EPHEMERAL_FIRST : port + 1;
        if (!bound_socket(port))
            return port;
    }
}

long udp_bind(struct udp_socket *socket, const struct solin_sockaddr_in *local)
{
    if (local->family != SOLIN_AF_INET || socket->port)
        return SOLIN_NET_INVALID;
    if (socket->dhcp && (local->port != 68 || local->address != SOLIN_INADDR_ANY))
        return SOLIN_NET_INVALID;
    if (local->address != SOLIN_INADDR_ANY && local->address != ipv4_address())
        return SOLIN_NET_ADDRESS_NOT_AVAILABLE;
    if (local->port && bound_socket(local->port))
        return SOLIN_NET_ADDRESS_IN_USE;
    socket->address = local->address;
    socket->port = local->port ? local->port : ephemeral_port();
    return 0;
}

long udp_connect(struct udp_socket *socket, const struct solin_sockaddr_in *peer)
{
    if (peer->family != SOLIN_AF_INET || !peer->port || socket->dhcp)
        return SOLIN_NET_INVALID;
    uint32_t hop;
    int result = ipv4_route(peer->address, &hop);
    if (result < 0)
        return result;
    if (!socket->port)
        socket->port = ephemeral_port();
    socket->peer = *peer;
    /* Changing the peer also changes which datagrams this socket accepts. */
    socket->head = socket->queued = 0;
    return 0;
}

long udp_address(const struct udp_socket *socket, bool peer, struct solin_sockaddr_in *address)
{
    if (peer && !socket->peer.port)
        return SOLIN_NET_NOT_CONNECTED;
    uint32_t local = socket->address;
    if (!local && socket->peer.port)
        local = ipv4_address();
    *address = peer ? socket->peer :
        (struct solin_sockaddr_in){SOLIN_AF_INET, socket->port, local};
    return 0;
}

long udp_send(struct udp_socket *socket, const void *buffer, size_t count,
              const struct solin_sockaddr_in *peer)
{
    if (peer->family != SOLIN_AF_INET || !peer->port || !peer->address)
        return SOLIN_NET_INVALID;
    if (count > SOLIN_UDP_MAX_PAYLOAD)
        return SOLIN_NET_TOO_BIG;
    bool broadcast = socket->dhcp && peer->address == UINT32_MAX;
    if (socket->dhcp && (socket->port != 68 || peer->port != 67))
        return SOLIN_NET_INVALID;
    if (!broadcast && !ipv4_is_configured())
        return SOLIN_NET_DOWN;

    uint32_t source = ipv4_address();
    if (socket->address != SOLIN_INADDR_ANY && socket->address != source)
        return SOLIN_NET_ADDRESS_NOT_AVAILABLE;
    if (!socket->port)
        socket->port = ephemeral_port();

    uint8_t packet[UDP_HEADER_BYTES + SOLIN_UDP_MAX_PAYLOAD];
    unsigned bytes = UDP_HEADER_BYTES + count;
    write16(packet, socket->port);
    write16(packet + 2, peer->port);
    write16(packet + 4, bytes);
    write16(packet + 6, 0);
    if (count)
        memcpy(packet + UDP_HEADER_BYTES, buffer, count);
    unsigned checksum = udp_checksum(source, peer->address, packet, bytes);
    write16(packet + 6, checksum ? checksum : 0xffff);

    int result = broadcast ? ipv4_dhcp_broadcast(packet, bytes) :
                             ipv4_send(peer->address, SOLIN_IPPROTO_UDP, packet, bytes);
    return result < 0 ? (long)result : (long)count;
}

long udp_send_buffered(struct udp_socket *socket, const void *buffer, size_t count,
                       const struct solin_sockaddr_in *peer)
{
    if (!peer) {
        peer = &socket->peer;
        if (!peer->port)
            return SOLIN_NET_NOT_CONNECTED;
    }
    if (peer->family != SOLIN_AF_INET || !peer->port || !peer->address)
        return SOLIN_NET_INVALID;
    if (count > SOLIN_UDP_MAX_PAYLOAD)
        return SOLIN_NET_TOO_BIG;
    if (!socket->send_queued) {
        long result = udp_send(socket, buffer, count, peer);
        if (result != SOLIN_NET_AGAIN)
            return result;
        /* Keep a short backlog while IPv4 resolves the next hop's address. */
        socket->send_deadline = timer_ticks() + timer_frequency();
    }
    if (socket->send_queued == SEND_DEPTH)
        return SOLIN_FD_BLOCKED;
    struct datagram *entry = &socket->send_queue[(socket->send_head + socket->send_queued) % SEND_DEPTH];
    entry->peer = *peer;
    entry->size = count;
    if (count)
        memcpy(entry->data, buffer, count);
    ++socket->send_queued;
    return count;
}

bool udp_write_ready(const struct udp_socket *socket)
{
    return socket->send_queued < SEND_DEPTH;
}

void udp_poll(void)
{
    for (unsigned i = 0; i < SOCKET_COUNT; ++i) {
        struct udp_socket *socket = &sockets[i];
        if (!socket->used || !socket->send_queued)
            continue;
        uint64_t now = timer_ticks();
        if (now >= socket->send_deadline) {
            socket->send_head = socket->send_queued = 0;
            continue;
        }
        struct datagram *entry = &socket->send_queue[socket->send_head];
        if (udp_send(socket, entry->data, entry->size, &entry->peer) == SOLIN_NET_AGAIN)
            continue;
        socket->send_head = (socket->send_head + 1) % SEND_DEPTH;
        --socket->send_queued;
    }
}

void udp_receive(uint32_t source, uint32_t destination, const uint8_t *payload, unsigned bytes)
{
    if (bytes < UDP_HEADER_BYTES || bytes > UDP_HEADER_BYTES + SOLIN_UDP_MAX_PAYLOAD ||
        read16(payload + 4) != bytes)
        return;
    unsigned port = read16(payload + 2);
    if (!port)
        return;
    struct udp_socket *socket = bound_socket(port);
    if (!socket || (socket->address != SOLIN_INADDR_ANY && socket->address != destination) ||
        socket->queued == RECEIVE_DEPTH)
        return;
    /* Pre-address and broadcast replies are for the DHCP client alone. */
    if (socket->dhcp ? read16(payload) != 67 :
        (!ipv4_is_configured() || destination != ipv4_address()))
        return;
    if (socket->peer.port &&
        (socket->peer.address != source || socket->peer.port != read16(payload)))
        return;
    if (read16(payload + 6) && udp_checksum(source, destination, payload, bytes))
        return;

    unsigned tail = (socket->head + socket->queued) % RECEIVE_DEPTH;
    struct datagram *datagram = &socket->queue[tail];
    datagram->peer = (struct solin_sockaddr_in){SOLIN_AF_INET, read16(payload), source};
    datagram->size = bytes - UDP_HEADER_BYTES;
    memcpy(datagram->data, payload + UDP_HEADER_BYTES, datagram->size);
    ++socket->queued;
}

long udp_read(struct udp_socket *socket, void *buffer, size_t count,
              struct solin_sockaddr_in *peer, bool peek)
{
    if (!socket->port)
        return SOLIN_NET_NOT_BOUND;
    if (!socket->queued)
        return SOLIN_FD_BLOCKED;
    struct datagram *datagram = &socket->queue[socket->head];
    if (count > datagram->size)
        count = datagram->size;
    if (count)
        memcpy(buffer, datagram->data, count);
    if (peer)
        *peer = datagram->peer;
    if (!peek) {
        socket->head = (socket->head + 1) % RECEIVE_DEPTH;
        --socket->queued;
    }
    return count;
}

bool udp_is_dhcp_client(const struct udp_socket *socket)
{
    return socket->dhcp && socket->port == 68;
}

bool udp_ready(const struct udp_socket *socket)
{
    return socket->queued != 0;
}
