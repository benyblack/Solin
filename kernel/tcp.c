#include "tcp.h"
#include "fd.h"
#include "fd_abi.h"
#include "ipv4.h"
#include "solin.h"
#include <string.h>

enum {
    TIME_WAIT_COUNT = 32,
    BACKLOG_MAX = 8,
    EPHEMERAL_FIRST = 49152,
    EPHEMERAL_LAST = 65535,
    TCP_HEADER = 20,
    MSS_OPTION_BYTES = 4,
    MSS_DEFAULT = 536,
    MSS_MAX = IPV4_PAYLOAD_MAX - TCP_HEADER,
    INITIAL_FLIGHT_SEGMENTS = 4,
    RETRY_INITIAL_MS = 300,
    RETRY_MAX_MS = 2000,
    ACK_RETRY_MS = 100,
    TIMEOUT_MS = 12000,
    TIME_WAIT_MS = 4000,
    FIN = 0x01,
    SYN = 0x02,
    RST = 0x04,
    PSH = 0x08,
    ACK = 0x10,
};

enum tcp_state {
    TCP_FREE, TCP_IDLE, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RECEIVED,
    TCP_CONNECTED, TCP_FAILED,
};

struct tcp_endpoint {
    uint32_t address;
    uint16_t port;
};

struct tcp_socket {
    enum tcp_state state;
    int error;
    bool owns_port, connecting, detached, reuse_address;
    uint32_t bound_address;
    struct tcp_endpoint local, remote;
    struct tcp_socket *listener;
    struct tcp_socket *loopback_peer;
    unsigned backlog;
    uint64_t accept_order;
    bool loopback;

    uint32_t send_unacked, send_next, send_highest, receive_next;
    uint32_t window_sequence, window_ack;
    unsigned peer_window, mss;
    bool receive_fin, send_fin_acked, passive_close;

    unsigned receive_head, receive_count;
    unsigned send_head, send_count, send_flags, flight_limit, retry_ms;
    uint64_t send_deadline, retry_at, close_deadline;
    uint64_t probe_deadline, probe_at;
    bool write_blocked, waiting_for_window, ack_pending;
    uint64_t ack_retry_at;
};

struct tcp_segment {
    struct tcp_endpoint local, remote;
    uint32_t sequence, ack;
    unsigned flags, window, size, header;
    const uint8_t *packet, *data;
};

struct tcp_time_wait {
    struct tcp_endpoint local, remote;
    uint32_t sequence, ack;
    uint64_t deadline;
};

static struct tcp_socket sockets[TCP_SOCKET_COUNT];
static uint8_t *receive_buffers;
static unsigned receive_capacity;
static uint8_t *send_buffers;
static unsigned send_capacity;
static struct tcp_time_wait closed_connections[TIME_WAIT_COUNT];
static unsigned next_port = EPHEMERAL_FIRST;
static uint32_t next_sequence;
static uint64_t next_accept_order;

void tcp_init_buffers(void *receive, unsigned receive_bytes, void *send, unsigned send_bytes)
{
    receive_buffers = receive;
    receive_capacity = receive_bytes;
    send_buffers = send;
    send_capacity = send_bytes;
}

static unsigned read16(const uint8_t *data)
{
    return (unsigned)data[0] << 8 | data[1];
}

static uint32_t read32(const uint8_t *data)
{
    return (uint32_t)read16(data) << 16 | read16(data + 2);
}

static void write16(uint8_t *data, unsigned value)
{
    data[0] = value >> 8;
    data[1] = value;
}

static void write32(uint8_t *data, uint32_t value)
{
    write16(data, value >> 16);
    write16(data + 2, value);
}

static unsigned smaller(unsigned a, unsigned b)
{
    return a < b ? a : b;
}

static uint8_t *receive_storage(struct tcp_socket *socket)
{
    return receive_buffers + (socket - sockets) * receive_capacity;
}

static uint8_t *send_storage(struct tcp_socket *socket)
{
    return send_buffers + (socket - sockets) * send_capacity;
}

static void append_received(struct tcp_socket *socket, const void *data, unsigned count)
{
    uint8_t *buffer = receive_storage(socket);
    unsigned tail = (socket->receive_head + socket->receive_count) & (receive_capacity - 1);
    unsigned first = smaller(count, receive_capacity - tail);
    memcpy(buffer + tail, data, first);
    if (count > first)
        memcpy(buffer, (const uint8_t *)data + first, count - first);
    socket->receive_count += count;
}

static bool before(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static uint64_t after_ms(uint64_t now, unsigned ms)
{
    return now + (timer_frequency() * ms + 999) / 1000;
}

static unsigned checksum(uint32_t source, uint32_t destination,
                         const uint8_t *packet, unsigned size)
{
    unsigned sum = (source >> 16) + (source & 0xffff) +
                   (destination >> 16) + (destination & 0xffff) +
                   SOLIN_IPPROTO_TCP + size;
    unsigned i;
    for (i = 0; i + 1 < size; i += 2)
        sum += read16(packet + i);
    if (i < size)
        sum += (unsigned)packet[i] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return ~sum & 0xffff;
}

static int emit(const struct tcp_endpoint *local, const struct tcp_endpoint *remote,
                uint32_t sequence, uint32_t ack, unsigned flags,
                unsigned window, const uint8_t *data, unsigned size)
{
    uint8_t packet[IPV4_PAYLOAD_MAX];
    unsigned header = TCP_HEADER;
    memset(packet, 0, TCP_HEADER);
    if (flags & SYN) {
        packet[20] = 2;
        packet[21] = MSS_OPTION_BYTES;
        write16(packet + 22, MSS_MAX);
        header += MSS_OPTION_BYTES;
    }
    write16(packet, local->port);
    write16(packet + 2, remote->port);
    write32(packet + 4, sequence);
    write32(packet + 8, ack);
    packet[12] = (header / 4) << 4;
    packet[13] = flags;
    write16(packet + 14, window);
    if (size)
        memcpy(packet + header, data, size);
    write16(packet + 16, checksum(local->address, remote->address, packet, header + size));
    return ipv4_send(remote->address, SOLIN_IPPROTO_TCP, packet, header + size);
}

static unsigned receive_space(const struct tcp_socket *socket)
{
    return socket->receive_fin ? 0 : receive_capacity - socket->receive_count;
}

static int send_segment(const struct tcp_socket *socket, uint32_t sequence, unsigned flags,
                        const uint8_t *data, unsigned size)
{
    uint32_t ack = (flags & ACK) ? socket->receive_next : 0;
    return emit(&socket->local, &socket->remote, sequence, ack, flags,
                smaller(receive_space(socket), UINT16_MAX), data, size);
}

static void send_ack(struct tcp_socket *socket)
{
    socket->ack_pending = send_segment(socket, socket->send_highest, ACK, NULL, 0) < 0;
    if (socket->ack_pending)
        socket->ack_retry_at = after_ms(timer_ticks(), ACK_RETRY_MS);
}

static void fail(struct tcp_socket *socket, int error)
{
    if (socket->detached || socket->listener) {
        socket->state = TCP_FREE;
    } else {
        socket->error = error;
        socket->state = TCP_FAILED;
    }
}

static bool transmit_segment(struct tcp_socket *socket, uint32_t sequence, unsigned flags,
                             const uint8_t *data, unsigned size)
{
    int result = send_segment(socket, sequence, flags, data, size);
    if (result == SOLIN_NET_INVALID || result == SOLIN_NET_UNREACHABLE ||
        result == SOLIN_NET_DOWN || result == SOLIN_NET_NO_DEVICE ||
        result == SOLIN_NET_ADDRESS_NOT_AVAILABLE) {
        fail(socket, result);
    }
    if (result < 0)
        return false;
    uint32_t end = sequence + size + !!(flags & (SYN | FIN));
    if (before(socket->send_highest, end))
        socket->send_highest = end;
    if (flags & ACK)
        socket->ack_pending = false;
    return true;
}

static void transmit(struct tcp_socket *socket, uint64_t now)
{
    transmit_segment(socket, socket->send_unacked, socket->send_flags, NULL, 0);
    socket->retry_at = after_ms(now, socket->retry_ms);
    socket->retry_ms = smaller(socket->retry_ms * 2, RETRY_MAX_MS);
}

static void transmit_data(struct tcp_socket *socket, uint64_t now)
{
    if (socket->send_next != socket->send_unacked && now >= socket->retry_at) {
        /* Restart at the oldest unacknowledged byte on loss. Keep SND.MAX
           so a cumulative ACK for the original flight remains acceptable. */
        socket->send_next = socket->send_unacked;
        socket->flight_limit = socket->mss;
        socket->retry_ms = smaller(socket->retry_ms * 2, RETRY_MAX_MS);
    }
    unsigned sent = socket->send_next - socket->send_unacked;
    if (!sent && now < socket->retry_at)
        return;
    unsigned limit = smaller(socket->send_count, smaller(socket->peer_window, socket->flight_limit));
    uint8_t *buffer = send_storage(socket);
    while (sent < limit) {
        unsigned head = (socket->send_head + sent) & (send_capacity - 1);
        unsigned size = smaller(socket->mss, smaller(limit - sent, send_capacity - head));
        if (!transmit_segment(socket, socket->send_next, ACK | PSH, buffer + head, size)) {
            if (!sent)
                socket->retry_at = after_ms(now, ACK_RETRY_MS);
            return;
        }
        if (!sent)
            socket->retry_at = after_ms(now, socket->retry_ms);
        socket->send_next += size;
        sent += size;
    }
}

static void reset_retry(struct tcp_socket *socket, uint64_t now)
{
    socket->retry_ms = RETRY_INITIAL_MS;
    socket->retry_at = now;
    socket->send_deadline = after_ms(now, TIMEOUT_MS);
}

static void queue_segment(struct tcp_socket *socket, unsigned flags, uint64_t now)
{
    socket->send_flags = flags;
    reset_retry(socket, now);
}

static void wait_for_window(struct tcp_socket *socket, uint64_t now)
{
    if (socket->waiting_for_window)
        return;
    socket->waiting_for_window = true;
    socket->probe_at = after_ms(now, RETRY_INITIAL_MS);
    socket->probe_deadline = after_ms(now, TIMEOUT_MS);
}

static void poll_window(struct tcp_socket *socket, uint64_t now)
{
    if (now >= socket->probe_deadline) {
        fail(socket, SOLIN_NET_TIMED_OUT);
    } else if (now >= socket->probe_at) {
        /* One byte before SND.UNA prompts a fresh window advertisement
           without introducing a sequence number or a byte into the stream. */
        const uint8_t probe = 0;
        send_segment(socket, socket->send_unacked - 1, ACK, &probe, 1);
        socket->probe_at = after_ms(now, RETRY_MAX_MS);
    }
}

static bool transmit_waiting(const struct tcp_socket *socket)
{
    return socket->send_count || (socket->send_flags & (SYN | FIN));
}

static void poll_socket(struct tcp_socket *socket, uint64_t now)
{
    if (socket->state == TCP_CONNECTED && socket->detached) {
        if (now >= socket->close_deadline) {
            socket->state = TCP_FREE;
            return;
        }
        if (!transmit_waiting(socket) && !socket->send_fin_acked) {
            socket->passive_close = socket->receive_fin;
            queue_segment(socket, FIN | ACK, now);
        }
    }

    if (socket->state == TCP_CONNECTED && !socket->peer_window &&
        (transmit_waiting(socket) || socket->write_blocked)) {
        wait_for_window(socket, now);
        poll_window(socket, now);
    } else if (transmit_waiting(socket)) {
        if (now >= socket->send_deadline)
            fail(socket, SOLIN_NET_TIMED_OUT);
        else if (socket->send_count)
            transmit_data(socket, now);
        else if (now >= socket->retry_at)
            transmit(socket, now);
    }

    if (socket->state != TCP_FREE && socket->state != TCP_FAILED &&
        socket->ack_pending && now >= socket->ack_retry_at)
        send_ack(socket);
}

void tcp_poll(void)
{
    uint64_t now = timer_ticks();
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i)
        if (!sockets[i].loopback && sockets[i].state >= TCP_SYN_SENT && sockets[i].state <= TCP_CONNECTED)
            poll_socket(&sockets[i], now);
}

void tcp_network_changed(void)
{
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i)
        if (sockets[i].state >= TCP_SYN_SENT && sockets[i].state <= TCP_CONNECTED &&
            sockets[i].local.address != SOLIN_INADDR_LOOPBACK)
            fail(&sockets[i], SOLIN_NET_DOWN);
    for (unsigned i = 0; i < TIME_WAIT_COUNT; ++i)
        if (closed_connections[i].local.address != SOLIN_INADDR_LOOPBACK)
            closed_connections[i].deadline = 0;
}

struct tcp_socket *tcp_open(void)
{
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i) {
        struct tcp_socket *socket = &sockets[i];
        if (socket->state == TCP_FREE) {
            memset(socket, 0, sizeof(*socket));
            socket->state = TCP_IDLE;
            return socket;
        }
    }
    return NULL;
}

static bool port_reserved(unsigned port)
{
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i)
        if (sockets[i].state != TCP_FREE && sockets[i].owns_port && sockets[i].local.port == port)
            return true;
    return false;
}

void tcp_set_reuse_address(struct tcp_socket *socket, bool enabled)
{
    socket->reuse_address = enabled;
}

bool tcp_reuse_address(const struct tcp_socket *socket)
{
    return socket->reuse_address;
}

static bool bind_conflict(const struct tcp_socket *candidate, unsigned port)
{
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i) {
        const struct tcp_socket *socket = &sockets[i];
        if (socket->state == TCP_FREE || !socket->owns_port || socket->local.port != port)
            continue;
        if (!candidate->reuse_address || !socket->reuse_address || !socket->detached)
            return true;
    }
    return false;
}

static unsigned ephemeral_port(void)
{
    for (;;) {
        unsigned port = next_port;
        next_port = port == EPHEMERAL_LAST ? EPHEMERAL_FIRST : port + 1;
        if (!port_reserved(port))
            return port;
    }
}

static bool same_endpoint(const struct tcp_endpoint *a, const struct tcp_endpoint *b)
{
    return a->port == b->port && a->address == b->address;
}

static struct tcp_time_wait *closed_connection(const struct tcp_endpoint *local,
                                               const struct tcp_endpoint *remote)
{
    uint64_t now = timer_ticks();
    for (unsigned i = 0; i < TIME_WAIT_COUNT; ++i) {
        struct tcp_time_wait *entry = &closed_connections[i];
        if (entry->deadline > now && same_endpoint(&entry->local, local) &&
            same_endpoint(&entry->remote, remote))
            return entry;
    }
    return NULL;
}

static struct tcp_socket *connection(const struct tcp_endpoint *local,
                                     const struct tcp_endpoint *remote)
{
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i) {
        struct tcp_socket *socket = &sockets[i];
        if (socket->state >= TCP_SYN_SENT && socket->state <= TCP_CONNECTED &&
            same_endpoint(&socket->local, local) && same_endpoint(&socket->remote, remote))
            return socket;
    }
    return NULL;
}

long tcp_bind(struct tcp_socket *socket, const struct solin_sockaddr_in *local)
{
    if (local->family != SOLIN_AF_INET || socket->state != TCP_IDLE || socket->local.port)
        return SOLIN_NET_INVALID;
    if (local->address != SOLIN_INADDR_ANY && local->address != SOLIN_INADDR_LOOPBACK &&
        local->address != ipv4_address())
        return SOLIN_NET_ADDRESS_NOT_AVAILABLE;
    if (local->port && bind_conflict(socket, local->port))
        return SOLIN_NET_ADDRESS_IN_USE;
    socket->local.port = local->port ? local->port : ephemeral_port();
    socket->bound_address = local->address;
    socket->owns_port = true;
    return 0;
}

long tcp_listen(struct tcp_socket *socket, unsigned backlog)
{
    if (socket->state != TCP_IDLE && socket->state != TCP_LISTEN)
        return SOLIN_NET_INVALID;
    if (!socket->local.port)
        return SOLIN_NET_NOT_BOUND;
    socket->backlog = backlog ? smaller(backlog, BACKLOG_MAX) : 1;
    socket->state = TCP_LISTEN;
    return 0;
}

bool tcp_listens_on(const struct tcp_socket *socket, unsigned port)
{
    return socket->state == TCP_LISTEN && socket->local.port == port;
}

static void start_send_sequence(struct tcp_socket *socket)
{
    if (!next_sequence)
        next_sequence = (uint32_t)timer_ticks();
    next_sequence += 65537;
    socket->send_highest = socket->send_unacked = next_sequence;
}

static struct tcp_socket *find_listener(const struct tcp_endpoint *local);

static bool backlog_full(const struct tcp_socket *listener)
{
    unsigned count = 0;
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i)
        if (sockets[i].state != TCP_FREE && sockets[i].listener == listener)
            ++count;
    return count >= listener->backlog;
}

/* Two endpoints owned by this kernel can exchange a byte stream directly.
   Keep the packet path for network traffic and loopback connection retries. */
static bool connect_loopback(struct tcp_socket *socket)
{
    struct tcp_socket *listener = find_listener(&socket->remote);
    if (!listener || backlog_full(listener))
        return false;
    struct tcp_socket *child = tcp_open();
    if (!child)
        return false;
    child->listener = listener;
    child->accept_order = ++next_accept_order;
    child->local = socket->remote;
    child->remote = socket->local;
    child->state = socket->state = TCP_CONNECTED;
    child->loopback = socket->loopback = true;
    child->loopback_peer = socket;
    socket->loopback_peer = child;
    return true;
}

long tcp_connect(struct tcp_socket *socket, const struct solin_sockaddr_in *peer)
{
    if (peer->family != SOLIN_AF_INET || !peer->port || !peer->address)
        return SOLIN_NET_INVALID;
    if (socket->state == TCP_IDLE) {
        bool loopback = peer->address == SOLIN_INADDR_LOOPBACK;
        if (!loopback && !ipv4_is_configured())
            return SOLIN_NET_DOWN;
        uint32_t address = loopback ? SOLIN_INADDR_LOOPBACK : ipv4_address();
        if (socket->bound_address != SOLIN_INADDR_ANY && socket->bound_address != address)
            return SOLIN_NET_ADDRESS_NOT_AVAILABLE;
        if (!socket->local.port) {
            socket->owns_port = true;
            socket->local.port = ephemeral_port();
        }
        socket->local.address = address;
        socket->remote = (struct tcp_endpoint){peer->address, peer->port};
        if (connection(&socket->local, &socket->remote) ||
            closed_connection(&socket->local, &socket->remote))
            return SOLIN_NET_ADDRESS_IN_USE;
        if (loopback && connect_loopback(socket))
            return 0;
        socket->state = TCP_SYN_SENT;
        socket->error = 0;
        socket->connecting = true;
        start_send_sequence(socket);
        uint64_t now = timer_ticks();
        queue_segment(socket, SYN, now);
        transmit(socket, now);
    }
    if (socket->connecting &&
        (peer->address != socket->remote.address || peer->port != socket->remote.port))
        return SOLIN_NET_ALREADY_CONNECTED;
    if (socket->state == TCP_SYN_SENT)
        return SOLIN_FD_BLOCKED;
    if (socket->state == TCP_FAILED) {
        long error = socket->error;
        if (socket->connecting) {
            socket->connecting = false;
            socket->state = TCP_IDLE;
        }
        return error;
    }
    if (socket->state != TCP_CONNECTED)
        return SOLIN_NET_INVALID;
    if (!socket->connecting)
        return SOLIN_NET_ALREADY_CONNECTED;
    socket->connecting = false;
    return 0;
}

bool tcp_connect_ready(const struct tcp_socket *socket)
{
    return socket->state != TCP_SYN_SENT;
}

static struct tcp_socket *accept_child(const struct tcp_socket *listener)
{
    struct tcp_socket *first = NULL;
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i) {
        struct tcp_socket *socket = &sockets[i];
        if (socket->state == TCP_CONNECTED && socket->listener == listener &&
            (!first || socket->accept_order < first->accept_order))
            first = socket;
    }
    return first;
}

long tcp_accept(struct tcp_socket *socket, struct tcp_socket **accepted,
                struct solin_sockaddr_in *peer)
{
    if (socket->state != TCP_LISTEN)
        return SOLIN_NET_INVALID;
    struct tcp_socket *child = accept_child(socket);
    if (!child)
        return SOLIN_FD_BLOCKED;
    child->listener = NULL;
    *accepted = child;
    *peer = (struct solin_sockaddr_in){SOLIN_AF_INET, child->remote.port, child->remote.address};
    return 0;
}

bool tcp_accept_ready(const struct tcp_socket *socket)
{
    return socket->state != TCP_LISTEN || accept_child(socket);
}

static void close_loopback(struct tcp_socket *socket, bool reset)
{
    struct tcp_socket *peer = socket->loopback_peer;
    if (peer) {
        peer->loopback_peer = NULL;
        if (reset)
            fail(peer, SOLIN_NET_CONNECTION_RESET);
        else
            peer->receive_fin = true;
    }
    socket->loopback_peer = NULL;
    socket->state = TCP_FREE;
}

void tcp_close(struct tcp_socket *socket)
{
    if (socket->loopback) {
        close_loopback(socket, false);
        return;
    }
    if (socket->state == TCP_LISTEN) {
        for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i) {
            struct tcp_socket *child = &sockets[i];
            if (child->state != TCP_FREE && child->listener == socket) {
                if (child->loopback) {
                    close_loopback(child, true);
                } else {
                    send_segment(child, child->send_highest, RST | ACK, NULL, 0);
                    child->state = TCP_FREE;
                }
            }
        }
    }
    if (socket->state != TCP_CONNECTED) {
        socket->state = TCP_FREE;
        return;
    }

    uint64_t now = timer_ticks();
    socket->detached = true;
    socket->close_deadline = after_ms(now, TIMEOUT_MS);
    socket->receive_count = 0;
    send_ack(socket);
    poll_socket(socket, now);
}

long tcp_read(struct tcp_socket *socket, void *buffer, size_t count, bool peek)
{
    if (socket->receive_count) {
        if (count > socket->receive_count)
            count = socket->receive_count;
        if (!count)
            return 0;
        unsigned head = socket->receive_head;
        uint8_t *source = receive_storage(socket);
        unsigned first = smaller(count, receive_capacity - head);
        memcpy(buffer, source + head, first);
        if (count > first)
            memcpy((uint8_t *)buffer + first, source, count - first);
        if (peek)
            return count;
        socket->receive_head = (head + count) & (receive_capacity - 1);
        socket->receive_count -= count;
        if (!socket->loopback && socket->state == TCP_CONNECTED && !socket->receive_fin)
            send_ack(socket);
        return count;
    }
    if (socket->state == TCP_FAILED && socket->error)
        return socket->error;
    if (socket->state != TCP_CONNECTED)
        return SOLIN_NET_NOT_CONNECTED;
    return !count || socket->receive_fin ? 0 : SOLIN_FD_BLOCKED;
}

long tcp_write(struct tcp_socket *socket, const void *buffer, size_t count)
{
    if (socket->state == TCP_FAILED && socket->error)
        return socket->error;
    if (socket->state != TCP_CONNECTED)
        return SOLIN_NET_NOT_CONNECTED;
    if (!count)
        return 0;
    if (socket->loopback) {
        struct tcp_socket *peer = socket->loopback_peer;
        if (!peer)
            return SOLIN_FD_BROKEN_PIPE;
        unsigned available = receive_space(peer);
        if (!available)
            return SOLIN_FD_BLOCKED;
        unsigned bytes = count < available ? count : available;
        append_received(peer, buffer, bytes);
        return bytes;
    }
    uint64_t now = timer_ticks();
    if (socket->send_count == send_capacity || !socket->peer_window) {
        socket->write_blocked = true;
        if (!socket->peer_window)
            wait_for_window(socket, now);
        return SOLIN_FD_BLOCKED;
    }

    socket->write_blocked = false;
    unsigned available = send_capacity - socket->send_count;
    unsigned bytes = count < available ? count : available;
    uint8_t *storage = send_storage(socket);
    unsigned tail = (socket->send_head + socket->send_count) & (send_capacity - 1);
    unsigned first = smaller(bytes, send_capacity - tail);
    memcpy(storage + tail, buffer, first);
    if (bytes > first)
        memcpy(storage, (const uint8_t *)buffer + first, bytes - first);
    if (!socket->send_count)
        reset_retry(socket, now);
    socket->send_count += bytes;
    transmit_data(socket, now);
    return socket->state == TCP_FAILED ? socket->error : (long)bytes;
}

bool tcp_ready(const struct tcp_socket *socket, bool writing)
{
    if (socket->state != TCP_CONNECTED)
        return true;
    if (writing) {
        if (socket->loopback)
            return !socket->loopback_peer ||
                   receive_space(socket->loopback_peer);
        return socket->send_count < send_capacity && socket->peer_window;
    }
    return socket->receive_count || socket->receive_fin;
}

unsigned tcp_events(const struct tcp_socket *socket)
{
    switch (socket->state) {
    case TCP_SYN_SENT:
        return 0;
    case TCP_LISTEN:
        return tcp_accept_ready(socket) ? TCP_EVENT_READ : 0;
    case TCP_FAILED:
        return TCP_EVENT_READ | TCP_EVENT_WRITE | TCP_EVENT_HANGUP |
               (socket->error ? TCP_EVENT_ERROR : 0);
    case TCP_CONNECTED:
        return (tcp_ready(socket, false) ? TCP_EVENT_READ : 0) |
               (tcp_ready(socket, true) ? TCP_EVENT_WRITE : 0) |
               (socket->receive_fin ? TCP_EVENT_PEER_FIN : 0);
    default:
        return TCP_EVENT_WRITE | TCP_EVENT_HANGUP;
    }
}

long tcp_take_error(struct tcp_socket *socket)
{
    long error = socket->state == TCP_FAILED ? socket->error : 0;
    socket->error = 0;
    if (socket->state == TCP_FAILED && socket->connecting) {
        socket->connecting = false;
        socket->state = TCP_IDLE;
    }
    if (socket->state == TCP_CONNECTED)
        socket->connecting = false;
    return error;
}

long tcp_address(const struct tcp_socket *socket, bool peer, struct solin_sockaddr_in *address)
{
    if (peer && socket->state != TCP_CONNECTED)
        return SOLIN_NET_NOT_CONNECTED;
    struct tcp_endpoint endpoint = peer ? socket->remote : socket->local;
    if (!peer && !endpoint.address)
        endpoint.address = socket->bound_address;
    *address = (struct solin_sockaddr_in){SOLIN_AF_INET, endpoint.port, endpoint.address};
    return 0;
}

static unsigned peer_mss(const struct tcp_segment *segment)
{
    for (unsigned offset = TCP_HEADER; offset < segment->header;) {
        const uint8_t *option = segment->packet + offset;
        if (!option[0])
            break;
        if (option[0] == 1) {
            ++offset;
            continue;
        }
        if (segment->header - offset < 2 || option[1] < 2 ||
            option[1] > segment->header - offset)
            break;
        if (option[0] == 2 && option[1] == MSS_OPTION_BYTES) {
            unsigned mss = read16(option + 2);
            if (mss)
                return smaller(mss, MSS_MAX);
        }
        offset += option[1];
    }
    return MSS_DEFAULT;
}

static struct tcp_socket *find_listener(const struct tcp_endpoint *local)
{
    for (unsigned i = 0; i < TCP_SOCKET_COUNT; ++i) {
        struct tcp_socket *socket = &sockets[i];
        if (socket->state == TCP_LISTEN && socket->local.port == local->port &&
            (socket->bound_address == SOLIN_INADDR_ANY || socket->bound_address == local->address))
            return socket;
    }
    return NULL;
}

static void receive_syn(struct tcp_socket *listener, const struct tcp_segment *segment)
{
    if (backlog_full(listener))
        return;
    struct tcp_socket *child = tcp_open();
    if (!child)
        return;
    child->listener = listener;
    child->state = TCP_SYN_RECEIVED;
    child->local = segment->local;
    child->remote = segment->remote;
    child->receive_next = segment->sequence + 1;
    child->mss = peer_mss(segment);
    start_send_sequence(child);
    uint64_t now = timer_ticks();
    queue_segment(child, SYN | ACK, now);
    transmit(child, now);
}

static void finish_handshake(struct tcp_socket *socket, const struct tcp_segment *segment)
{
    socket->state = TCP_CONNECTED;
    socket->send_next = socket->send_unacked = segment->ack;
    socket->flight_limit = smaller(INITIAL_FLIGHT_SEGMENTS * socket->mss, send_capacity);
    socket->send_flags = 0;
    socket->peer_window = segment->window;
    socket->window_sequence = segment->sequence;
    socket->window_ack = segment->ack;
    if (socket->listener)
        socket->accept_order = ++next_accept_order;
}

static void receive_syn_sent(struct tcp_socket *socket, const struct tcp_segment *segment)
{
    bool valid_ack = (segment->flags & ACK) && segment->ack == socket->send_unacked + 1 &&
                     segment->ack == socket->send_highest;
    if (!valid_ack) {
        if ((segment->flags & (ACK | RST)) == ACK)
            emit(&segment->local, &segment->remote, segment->ack, 0, RST, 0, NULL, 0);
        return;
    }
    if (segment->flags & RST) {
        fail(socket, SOLIN_NET_CONNECTION_REFUSED);
    } else if (segment->flags & SYN) {
        socket->receive_next = segment->sequence + 1;
        socket->mss = peer_mss(segment);
        finish_handshake(socket, segment);
        send_ack(socket);
    }
}

static bool receive_syn_received(struct tcp_socket *socket, const struct tcp_segment *segment)
{
    if ((segment->flags & (SYN | ACK | RST)) == SYN &&
        segment->sequence + 1 == socket->receive_next) {
        transmit(socket, timer_ticks());
        return false;
    }
    if (segment->sequence != socket->receive_next)
        return false;
    if (segment->flags & RST) {
        fail(socket, SOLIN_NET_CONNECTION_RESET);
        return false;
    }
    if ((segment->flags & (ACK | SYN)) != ACK ||
        segment->ack != socket->send_unacked + 1 || segment->ack != socket->send_highest)
        return false;
    finish_handshake(socket, segment);
    return true;
}

static bool segment_in_window(const struct tcp_socket *socket, uint32_t sequence, unsigned length)
{
    unsigned window = receive_space(socket);
    if (!window)
        return !length && sequence == socket->receive_next;
    if (!length)
        return sequence - socket->receive_next < window;
    return before(socket->receive_next, sequence + length) &&
           before(sequence, socket->receive_next + window);
}

static void acknowledge(struct tcp_socket *socket, const struct tcp_segment *segment, uint64_t now)
{
    if (before(segment->ack, socket->send_unacked))
        return;
    unsigned acked = segment->ack - socket->send_unacked;
    if (acked) {
        socket->send_unacked = segment->ack;
        if (socket->send_flags & FIN) {
            socket->send_fin_acked = true;
            socket->send_flags = 0;
        } else {
            socket->send_count -= acked;
            socket->send_head = (socket->send_head + acked) & (send_capacity - 1);
            socket->flight_limit = smaller(socket->flight_limit + acked, send_capacity);
            if (before(socket->send_next, segment->ack))
                socket->send_next = segment->ack;
        }
        if (transmit_waiting(socket)) {
            reset_retry(socket, now);
            if (socket->send_next != socket->send_unacked)
                socket->retry_at = after_ms(now, socket->retry_ms);
        }
    }
    if (before(socket->window_sequence, segment->sequence) ||
        (socket->window_sequence == segment->sequence && !before(segment->ack, socket->window_ack))) {
        bool reopened = !socket->peer_window && segment->window;
        socket->peer_window = segment->window;
        socket->window_sequence = segment->sequence;
        socket->window_ack = segment->ack;
        if (socket->waiting_for_window) {
            if (reopened) {
                socket->waiting_for_window = false;
                socket->send_next = socket->send_unacked;
                reset_retry(socket, now);
            } else {
                socket->probe_deadline = after_ms(now, TIMEOUT_MS);
            }
        }
    }
}

static void receive_data(struct tcp_socket *socket, const struct tcp_segment *segment)
{
    unsigned skip = socket->receive_next - segment->sequence;
    if (skip > segment->size)
        return;
    unsigned window = receive_space(socket);
    unsigned bytes = smaller(segment->size - skip, window);
    if (bytes && !socket->detached)
        append_received(socket, segment->data + skip, bytes);
    socket->receive_next += bytes;
    if ((segment->flags & FIN) && bytes < window && skip + bytes == segment->size) {
        ++socket->receive_next;
        socket->receive_fin = true;
    }
}

static void finish_close(struct tcp_socket *socket, uint64_t now)
{
    /* A passive closer receives the final ACK. An active closer keeps enough
       state to answer a retransmission of the peer's FIN. */
    if (!socket->passive_close) {
        struct tcp_time_wait *entry = &closed_connections[0];
        for (unsigned i = 1; i < TIME_WAIT_COUNT; ++i)
            if (closed_connections[i].deadline < entry->deadline)
                entry = &closed_connections[i];
        *entry = (struct tcp_time_wait){
            socket->local, socket->remote, socket->send_highest, socket->receive_next,
            after_ms(now, TIME_WAIT_MS),
        };
    }
    socket->state = TCP_FREE;
}

static void receive_connected(struct tcp_socket *socket, const struct tcp_segment *segment)
{
    unsigned length = segment->size + !!(segment->flags & SYN) + !!(segment->flags & FIN);
    if (!segment_in_window(socket, segment->sequence, length)) {
        if (!(segment->flags & RST))
            send_ack(socket);
        return;
    }
    if (segment->flags & RST) {
        if (segment->sequence == socket->receive_next)
            fail(socket, SOLIN_NET_CONNECTION_RESET);
        else
            send_ack(socket);
        return;
    }
    if ((segment->flags & SYN) || before(socket->send_highest, segment->ack)) {
        send_ack(socket);
        return;
    }
    if (!(segment->flags & ACK))
        return;
    uint64_t now = timer_ticks();
    acknowledge(socket, segment, now);
    if (length) {
        receive_data(socket, segment);
        send_ack(socket);
    }
    if (socket->send_fin_acked && socket->receive_fin)
        finish_close(socket, now);
}

static void receive_time_wait(struct tcp_time_wait *entry, const struct tcp_segment *segment)
{
    if (!(segment->flags & RST) && (segment->size || (segment->flags & (SYN | FIN)))) {
        if ((segment->flags & FIN) && segment->sequence + segment->size + 1 == entry->ack)
            entry->deadline = after_ms(timer_ticks(), TIME_WAIT_MS);
        emit(&entry->local, &entry->remote, entry->sequence, entry->ack, ACK, 0, NULL, 0);
    }
}

void tcp_receive(uint32_t source, uint32_t destination, const uint8_t *payload, unsigned bytes)
{
    if (bytes < TCP_HEADER || bytes > IPV4_PAYLOAD_MAX)
        return;
    unsigned header = (payload[12] >> 4) * 4;
    if (header < TCP_HEADER || header > bytes || !read16(payload) || !read16(payload + 2) ||
        checksum(source, destination, payload, bytes))
        return;
    struct tcp_segment segment = {
        .local = {destination, read16(payload + 2)},
        .remote = {source, read16(payload)},
        .sequence = read32(payload + 4),
        .ack = read32(payload + 8),
        .flags = payload[13],
        .window = read16(payload + 14),
        .size = bytes - header,
        .header = header,
        .packet = payload,
        .data = payload + header,
    };
    struct tcp_socket *socket = connection(&segment.local, &segment.remote);
    if (socket) {
        if (socket->loopback)
            return;
        if (socket->state == TCP_SYN_SENT)
            receive_syn_sent(socket, &segment);
        else if (socket->state == TCP_CONNECTED || receive_syn_received(socket, &segment))
            receive_connected(socket, &segment);
        return;
    }
    if (segment.flags & RST)
        return;
    struct tcp_time_wait *entry = closed_connection(&segment.local, &segment.remote);
    if (entry) {
        receive_time_wait(entry, &segment);
        return;
    }
    struct tcp_socket *listener = find_listener(&segment.local);
    if (listener && (segment.flags & (SYN | ACK | FIN)) == SYN) {
        receive_syn(listener, &segment);
        return;
    }
    if (segment.flags & ACK) {
        emit(&segment.local, &segment.remote, segment.ack, 0, RST, 0, NULL, 0);
    } else {
        uint32_t end = segment.sequence + segment.size +
                       !!(segment.flags & SYN) + !!(segment.flags & FIN);
        emit(&segment.local, &segment.remote, 0, end, RST | ACK, 0, NULL, 0);
    }
}
