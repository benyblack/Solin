#include "ipv4.h"
#include "net_abi.h"
#include "netdev.h"
#include "process_abi.h"
#include "solin.h"
#include "udp.h"
#include "tcp.h"
#include <string.h>

enum {
    ETHERTYPE_IPV4 = 0x0800,
    ETHERTYPE_ARP = 0x0806,
    IPV4_HEADER = 20,
    PROTOCOL_ICMP = 1,
    ICMP_HEADER = 8,
    PING_BYTES = ICMP_HEADER + 8,
    ARP_BYTES = 28,
    ARP_REQUEST = 1,
    ARP_REPLY = 2,
    ARP_ENTRIES = 8,
    ARP_LIFETIME_SECONDS = 60,
};

struct neighbor {
    uint64_t updated;
    uint32_t address;
    uint8_t mac[6];
    bool resolved;
};

/* Local TCP delivery is deferred so ACKs cannot re-enter an active sender. */
enum { LOCAL_QUEUE_SIZE = 8 };
static struct {
    uint32_t address;
    unsigned length;
    uint8_t payload[IPV4_PAYLOAD_MAX];
} local_queue[LOCAL_QUEUE_SIZE];
static unsigned local_head, local_count;

static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};
static struct solin_ipv4_config configuration;
static struct neighbor neighbors[ARP_ENTRIES];
static struct ipv4_ping_state *pings[SOLIN_PROCESS_MAX];
static uint32_t generation;
static uint64_t next_cookie;

static uint16_t read16(const uint8_t *p)
{
    return (uint16_t)p[0] << 8 | p[1];
}

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)read16(p) << 16 | read16(p + 2);
}

static void write16(uint8_t *p, uint16_t value)
{
    p[0] = value >> 8;
    p[1] = value;
}

static void write32(uint8_t *p, uint32_t value)
{
    write16(p, value >> 16);
    write16(p + 2, value);
}

static uint16_t checksum(const uint8_t *p, unsigned bytes)
{
    uint32_t sum = 0;
    while (bytes >= 2) {
        sum += read16(p);
        p += 2;
        bytes -= 2;
    }
    if (bytes)
        sum += (uint16_t)p[0] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static bool same_mac(const uint8_t *a, const uint8_t *b)
{
    for (unsigned i = 0; i < 6; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static bool unicast_mac(const uint8_t *mac)
{
    static const uint8_t zero[6];
    return !(mac[0] & 1) && !same_mac(mac, zero);
}

static bool unicast_address(uint32_t address)
{
    unsigned first = address >> 24;
    return first && first != 127 && first < 224;
}

static bool subnet_host(uint32_t address, uint32_t mask)
{
    uint32_t host_mask = ~mask;
    uint32_t host = address & host_mask;
    return host_mask <= 1 || (host && host != host_mask);
}

static bool on_link(uint32_t address)
{
    return ((address ^ configuration.address) & configuration.mask) == 0;
}

void ipv4_poll_local(void)
{
    unsigned pending = local_count;
    while (pending--) {
        uint32_t address = local_queue[local_head].address;
        if (address)
            tcp_receive(address, address, local_queue[local_head].payload, local_queue[local_head].length);
        local_head = (local_head + 1) % LOCAL_QUEUE_SIZE;
        --local_count;
    }
}

int ipv4_configure(uint32_t address, uint32_t mask, uint32_t gateway)
{
    struct solin_ipv4_config config = {0};
    if (!netdev_mac(config.mac))
        return SOLIN_NET_NO_DEVICE;

    if (address || mask || gateway) {
        uint32_t host_mask = ~mask;
        if (!mask || (host_mask & (host_mask + 1)) ||
            !unicast_address(address) || !subnet_host(address, mask))
            return SOLIN_NET_INVALID;
        if (gateway && (!unicast_address(gateway) || gateway == address ||
                        ((gateway ^ address) & mask) || !subnet_host(gateway, mask)))
            return SOLIN_NET_INVALID;
        config.address = address;
        config.mask = mask;
        config.gateway = gateway;
        config.configured = 1;
    }

    config.present = 1;
    if (configuration.configured != config.configured || configuration.address != config.address ||
        configuration.mask != config.mask || configuration.gateway != config.gateway) {
        for (unsigned i = 0; i < LOCAL_QUEUE_SIZE; ++i)
            if (local_queue[i].address != SOLIN_INADDR_LOOPBACK)
                local_queue[i].address = 0;
        tcp_network_changed();
    }
    configuration = config;
    memset(neighbors, 0, sizeof(neighbors));
    ++generation;
    return 0;
}

void ipv4_status(struct solin_ipv4_config *out)
{
    *out = configuration;
    out->present = netdev_mac(out->mac);
}

uint32_t ipv4_address(void)
{
    return configuration.address;
}

bool ipv4_is_configured(void)
{
    return configuration.configured;
}

static void ethernet_header(uint8_t *frame, const uint8_t *destination, uint16_t protocol)
{
    memcpy(frame, destination, 6);
    memcpy(frame + 6, configuration.mac, 6);
    write16(frame + 12, protocol);
}

static int send_arp(uint16_t operation, const uint8_t *mac, uint32_t address)
{
    uint8_t frame[SOLIN_ETH_HEADER + ARP_BYTES] = {0};
    ethernet_header(frame, mac, ETHERTYPE_ARP);
    uint8_t *arp = frame + SOLIN_ETH_HEADER;
    write16(arp, 1);
    write16(arp + 2, ETHERTYPE_IPV4);
    arp[4] = 6;
    arp[5] = 4;
    write16(arp + 6, operation);
    memcpy(arp + 8, configuration.mac, 6);
    write32(arp + 14, configuration.address);
    if (operation == ARP_REPLY)
        memcpy(arp + 18, mac, 6);
    write32(arp + 24, address);
    return netdev_send(frame, sizeof(frame));
}

static struct neighbor *neighbor_entry(uint32_t address, uint64_t now)
{
    struct neighbor *oldest = &neighbors[0];
    for (unsigned i = 0; i < ARP_ENTRIES; ++i) {
        struct neighbor *entry = &neighbors[i];
        if (entry->address == address)
            return entry;
        if (!entry->address || (oldest->address && now - entry->updated > now - oldest->updated))
            oldest = entry;
    }
    return oldest;
}

static void receive_arp(const uint8_t *frame, unsigned bytes)
{
    if (bytes < SOLIN_ETH_HEADER + ARP_BYTES)
        return;
    const uint8_t *arp = frame + SOLIN_ETH_HEADER;
    const uint8_t *sender_mac = arp + 8;
    uint16_t operation = read16(arp + 6);
    uint32_t sender = read32(arp + 14);
    if (read16(arp) != 1 || read16(arp + 2) != ETHERTYPE_IPV4 || arp[4] != 6 || arp[5] != 4 ||
        read32(arp + 24) != configuration.address || !same_mac(sender_mac, frame + 6) ||
        !unicast_mac(sender_mac) || same_mac(sender_mac, configuration.mac) ||
        sender == configuration.address)
        return;

    bool local = same_mac(frame, configuration.mac);
    if (operation == ARP_REQUEST) {
        if (!local && !same_mac(frame, broadcast))
            return;
    } else if (operation != ARP_REPLY || !local || !same_mac(arp + 18, configuration.mac)) {
        return;
    }

    if (sender && (!unicast_address(sender) || !on_link(sender) ||
                   !subnet_host(sender, configuration.mask)))
        return;
    if (sender) {
        uint64_t now = timer_ticks();
        struct neighbor *entry = neighbor_entry(sender, now);
        if (operation == ARP_REQUEST || entry->address == sender) {
            entry->address = sender;
            entry->updated = now;
            entry->resolved = true;
            memcpy(entry->mac, sender_mac, 6);
        }
    }
    if (operation == ARP_REQUEST)
        send_arp(ARP_REPLY, sender_mac, sender);
}

static int next_hop_mac(uint32_t address, uint8_t mac[6])
{
    uint64_t now = timer_ticks();
    uint64_t frequency = timer_frequency();
    struct neighbor *entry = neighbor_entry(address, now);
    if (entry->address == address) {
        uint64_t age = now - entry->updated;
        if (entry->resolved && age < ARP_LIFETIME_SECONDS * frequency) {
            memcpy(mac, entry->mac, 6);
            return 0;
        }
        if (!entry->resolved && age < frequency / 4)
            return SOLIN_NET_AGAIN;
    }
    int result = send_arp(ARP_REQUEST, broadcast, address);
    if (result < 0)
        return result;
    entry->address = address;
    entry->updated = now;
    entry->resolved = false;
    return SOLIN_NET_AGAIN;
}

static int send_packet(const uint8_t *mac, uint32_t destination, uint8_t protocol,
                       const void *payload, unsigned bytes)
{
    uint8_t frame[SOLIN_ETH_FRAME_MAX];
    /* Before a lease is assigned, configuration has no station address. */
    if (!netdev_mac(frame + 6))
        return SOLIN_NET_NO_DEVICE;
    memcpy(frame, mac, 6);
    write16(frame + 12, ETHERTYPE_IPV4);
    uint8_t *ip = frame + SOLIN_ETH_HEADER;
    memset(ip, 0, IPV4_HEADER);
    ip[0] = 0x45;
    write16(ip + 2, IPV4_HEADER + bytes);
    write16(ip + 6, 0x4000); /* Don't fragment. */
    ip[8] = 64;
    ip[9] = protocol;
    write32(ip + 12, configuration.address);
    write32(ip + 16, destination);
    write16(ip + 10, checksum(ip, IPV4_HEADER));
    if (bytes)
        memcpy(ip + IPV4_HEADER, payload, bytes);
    int result = netdev_send(frame, SOLIN_ETH_HEADER + IPV4_HEADER + bytes);
    return result < 0 ? result : (int)bytes;
}

int ipv4_dhcp_broadcast(const void *payload, unsigned bytes)
{
    if (bytes > IPV4_PAYLOAD_MAX)
        return SOLIN_NET_TOO_BIG;
    return send_packet(broadcast, UINT32_MAX, IPV4_PROTOCOL_UDP, payload, bytes);
}

int ipv4_route(uint32_t destination, uint32_t *hop)
{
    if (!configuration.configured) {
        uint8_t mac[6];
        return netdev_mac(mac) ? SOLIN_NET_DOWN : SOLIN_NET_NO_DEVICE;
    }
    if (!unicast_address(destination) || (on_link(destination) &&
        !subnet_host(destination, configuration.mask)))
        return SOLIN_NET_INVALID;
    *hop = on_link(destination) ? destination : configuration.gateway;
    return *hop ? 0 : SOLIN_NET_UNREACHABLE;
}

int ipv4_send(uint32_t destination, uint8_t protocol, const void *payload, unsigned bytes)
{
    if (bytes > IPV4_PAYLOAD_MAX)
        return SOLIN_NET_TOO_BIG;
    if (protocol == SOLIN_IPPROTO_TCP && (destination == SOLIN_INADDR_LOOPBACK ||
        (configuration.configured && destination == configuration.address))) {
        if (local_count == LOCAL_QUEUE_SIZE)
            return SOLIN_NET_AGAIN;
        unsigned tail = (local_head + local_count) % LOCAL_QUEUE_SIZE;
        memcpy(local_queue[tail].payload, payload, bytes);
        local_queue[tail].address = destination;
        local_queue[tail].length = bytes;
        ++local_count;
        return bytes;
    }
    uint32_t hop;
    int result = ipv4_route(destination, &hop);
    if (result < 0)
        return result;
    if (destination == configuration.address && protocol == IPV4_PROTOCOL_UDP) {
        udp_receive(destination, destination, payload, bytes);
        return bytes;
    }
    uint8_t mac[6];
    result = next_hop_mac(hop, mac);
    return result < 0 ? result : send_packet(mac, destination, protocol, payload, bytes);
}

static void receive_icmp(const uint8_t *mac, uint32_t source, const uint8_t *icmp, unsigned bytes)
{
    if (bytes < ICMP_HEADER || icmp[1] || checksum(icmp, bytes))
        return;
    if (icmp[0] == 8) {
        uint8_t reply[IPV4_PAYLOAD_MAX];
        memcpy(reply, icmp, bytes);
        reply[0] = 0;
        write16(reply + 2, 0);
        write16(reply + 2, checksum(reply, bytes));
        send_packet(mac, source, PROTOCOL_ICMP, reply, bytes);
    } else if (icmp[0] == 0 && bytes == PING_BYTES) {
        uint64_t cookie = (uint64_t)read32(icmp + 8) << 32 | read32(icmp + 12);
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            struct ipv4_ping_state *state = pings[i];
            if (state && state->sent && state->generation == generation &&
                state->cookie == cookie && state->destination == source &&
                read32(icmp + 4) == (uint32_t)cookie && timer_ticks() < state->deadline)
                state->received = true;
        }
    }
}

static void receive_packet(const uint8_t *frame, unsigned bytes)
{
    uint8_t mac[6];
    if (bytes < SOLIN_ETH_HEADER + IPV4_HEADER || !netdev_mac(mac) ||
        (!same_mac(frame, mac) && !same_mac(frame, broadcast)) || !unicast_mac(frame + 6))
        return;
    const uint8_t *ip = frame + SOLIN_ETH_HEADER;
    unsigned header = (ip[0] & 15) * 4;
    unsigned length = read16(ip + 2);
    uint32_t source = read32(ip + 12);
    if ((ip[0] >> 4) != 4 || header < IPV4_HEADER || length < header ||
        length > IPV4_HEADER + IPV4_PAYLOAD_MAX || length > bytes - SOLIN_ETH_HEADER ||
        (read16(ip + 6) & 0xbfff) || !ip[8] ||
        !unicast_address(source) || source == configuration.address ||
        (configuration.configured && on_link(source) && !subnet_host(source, configuration.mask)) ||
        checksum(ip, header))
        return;

    uint32_t destination = read32(ip + 16);
    bool local = configuration.configured && destination == configuration.address && same_mac(frame, mac);
    if (!local) {
        /* Servers may unicast an OFFER to the proposed IP at our Ethernet MAC. */
        const uint8_t *udp = ip + header;
        if (ip[9] == IPV4_PROTOCOL_UDP && length - header >= 8 &&
            read16(udp) == 67 && read16(udp + 2) == 68 &&
            (destination == UINT32_MAX || (!configuration.configured &&
             same_mac(frame, mac) && unicast_address(destination))))
            udp_receive(source, destination, udp, length - header);
        return;
    }
    if (ip[9] == PROTOCOL_ICMP)
        receive_icmp(frame + 6, source, ip + header, length - header);
    else if (ip[9] == SOLIN_IPPROTO_TCP)
        tcp_receive(source, configuration.address, ip + header, length - header);
    else if (ip[9] == IPV4_PROTOCOL_UDP)
        udp_receive(source, configuration.address, ip + header, length - header);
}

bool ipv4_receive(const void *data, unsigned bytes)
{
    if (bytes < SOLIN_ETH_HEADER)
        return false;
    const uint8_t *frame = data;
    switch (read16(frame + 12)) {
    case ETHERTYPE_ARP:
        if (configuration.configured)
            receive_arp(frame, bytes);
        return true;
    case ETHERTYPE_IPV4:
        receive_packet(frame, bytes);
        return true;
    default:
        return false;
    }
}

static bool start_ping(uint32_t destination, unsigned timeout_ms, struct ipv4_ping_state *state)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        if (!pings[i]) {
            uint64_t now = timer_ticks();
            if (!next_cookie)
                next_cookie = now;
            state->cookie = ++next_cookie;
            state->destination = destination;
            state->generation = generation;
            state->deadline = now + (timeout_ms * timer_frequency() + 999) / 1000;
            pings[i] = state;
            return true;
        }
    }
    return false;
}

void ipv4_ping_cancel(struct ipv4_ping_state *state)
{
    if (state->cookie) {
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            if (pings[i] == state) {
                pings[i] = NULL;
                break;
            }
        }
        memset(state, 0, sizeof(*state));
    }
}

bool ipv4_ping_ready(const struct ipv4_ping_state *state)
{
    return !state->sent || state->generation != generation || state->received ||
           timer_ticks() >= state->deadline;
}

int ipv4_ping_step(uint32_t destination, unsigned timeout_ms, struct ipv4_ping_state *state)
{
    if (!state->cookie) {
        if (!timeout_ms || timeout_ms > SOLIN_PING_MAX_MS)
            return SOLIN_NET_INVALID;
        if (configuration.configured && destination == configuration.address)
            return 0;
        if (!start_ping(destination, timeout_ms, state))
            return SOLIN_NET_NO_BUFFERS;
    }

    int result;
    if (state->generation != generation) {
        result = SOLIN_NET_DOWN;
    } else if (state->received) {
        result = 0;
    } else if (timer_ticks() >= state->deadline) {
        result = SOLIN_NET_TIMED_OUT;
    } else if (state->sent) {
        return SOLIN_NET_AGAIN;
    } else {
        uint8_t icmp[PING_BYTES] = {8};
        write32(icmp + 4, state->cookie);
        write32(icmp + 8, state->cookie >> 32);
        write32(icmp + 12, state->cookie);
        write16(icmp + 2, checksum(icmp, sizeof(icmp)));
        result = ipv4_send(state->destination, PROTOCOL_ICMP, icmp, sizeof(icmp));
        if (result >= 0) {
            state->sent = true;
            return SOLIN_NET_AGAIN;
        }
        if (result == SOLIN_NET_AGAIN)
            return result;
    }
    ipv4_ping_cancel(state);
    return result;
}
