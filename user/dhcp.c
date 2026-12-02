#include "net-config.h"

enum {
    DHCP_SERVER_PORT = 67,
    DHCP_CLIENT_PORT = 68,
    DHCP_OPTIONS = 240,
    DHCP_MIN_PACKET = 300,
    DHCP_DISCOVER = 1,
    DHCP_OFFER = 2,
    DHCP_REQUEST = 3,
    DHCP_ACK = 5,
    DHCP_NAK = 6,
    DHCP_OPT_MASK = 1,
    DHCP_OPT_ROUTER = 3,
    DHCP_OPT_DNS = 6,
    DHCP_OPT_ADDRESS = 50,
    DHCP_OPT_LEASE = 51,
    DHCP_OPT_OVERLOAD = 52,
    DHCP_OPT_TYPE = 53,
    DHCP_OPT_SERVER = 54,
    DHCP_OPT_PARAMETERS = 55,
    DHCP_OPT_RENEW = 58,
    DHCP_OPT_REBIND = 59,
    DHCP_OPT_CLIENT_ID = 61,
    DHCP_OPT_END = 255,
};

enum dhcp_phase { SELECTING, REQUESTING, BOUND, RENEWING, REBINDING };

struct dhcp_lease {
    uint32_t address, mask, gateway, dns, server;
};

struct dhcp_reply {
    struct dhcp_lease lease;
    uint32_t duration, renew, rebind;
    unsigned type, overload;
};

struct dhcp_client {
    struct dhcp_lease lease, offer;
    uint8_t mac[6];
    enum dhcp_phase phase;
    int fd;
    uint32_t xid, random;
    unsigned attempts, retry;
    unsigned long started, first_request, next_send;
    unsigned long renew_at, rebind_at, expires_at;
    bool requested;
};

static uint32_t read_ipv4(const uint8_t *bytes)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i)
        value = (value << 8) | bytes[i];
    return value;
}

static void put_ipv4(uint8_t *bytes, uint32_t value)
{
    for (unsigned i = 4; i; --i) {
        bytes[i - 1] = value;
        value >>= 8;
    }
}

static bool unicast(uint32_t address)
{
    unsigned first = address >> 24;
    return first && first != 127 && first < 224;
}

static bool parse_options(const uint8_t *data, unsigned length, struct dhcp_reply *reply,
                          bool main_options)
{
    unsigned offset = 0;
    while (offset < length) {
        unsigned code = data[offset++];
        if (code == DHCP_OPT_END)
            return true;
        if (!code)
            continue;
        if (offset == length)
            return false;
        unsigned size = data[offset++];
        if (size > length - offset)
            return false;
        const uint8_t *value = data + offset;
        offset += size;
        switch (code) {
        case DHCP_OPT_TYPE:
            if (!main_options || size != 1 || reply->type)
                return false;
            reply->type = value[0];
            break;
        case DHCP_OPT_OVERLOAD:
            if (!main_options || size != 1 || reply->overload || !value[0] || value[0] > 3)
                return false;
            reply->overload = value[0];
            break;
        case DHCP_OPT_MASK:
        case DHCP_OPT_SERVER:
        case DHCP_OPT_LEASE:
        case DHCP_OPT_RENEW:
        case DHCP_OPT_REBIND:
            if (size != 4)
                return false;
            if (code == DHCP_OPT_MASK)
                reply->lease.mask = read_ipv4(value);
            else if (code == DHCP_OPT_SERVER)
                reply->lease.server = read_ipv4(value);
            else if (code == DHCP_OPT_LEASE)
                reply->duration = read_ipv4(value);
            else if (code == DHCP_OPT_RENEW)
                reply->renew = read_ipv4(value);
            else
                reply->rebind = read_ipv4(value);
            break;
        case DHCP_OPT_ROUTER:
        case DHCP_OPT_DNS:
            if (!size || size % 4)
                return false;
            for (unsigned i = 0; i < size; i += 4) {
                uint32_t address = read_ipv4(value + i);
                if (!unicast(address))
                    continue;
                if (code == DHCP_OPT_ROUTER && !reply->lease.gateway)
                    reply->lease.gateway = address;
                if (code == DHCP_OPT_DNS && !reply->lease.dns)
                    reply->lease.dns = address;
            }
            break;
        }
    }
    return false;
}

static bool parse_reply(const struct dhcp_client *client, const uint8_t *data,
                        unsigned length, struct dhcp_reply *reply)
{
    if (length <= DHCP_OPTIONS || data[0] != 2 || data[1] != 1 || data[2] != 6 ||
        read_ipv4(data + 4) != client->xid || read_ipv4(data + 236) != 0x63825363)
        return false;
    for (unsigned i = 0; i < 6; ++i) {
        if (data[28 + i] != client->mac[i])
            return false;
    }
    if (!parse_options(data + DHCP_OPTIONS, length - DHCP_OPTIONS, reply, true) ||
        ((reply->overload & 1) && !parse_options(data + 108, 128, reply, false)) ||
        ((reply->overload & 2) && !parse_options(data + 44, 64, reply, false)))
        return false;
    reply->lease.address = read_ipv4(data + 16);
    return unicast(reply->lease.server);
}

static void send_request(struct dhcp_client *client, unsigned long now)
{
    uint8_t data[DHCP_MIN_PACKET];
    for (unsigned i = 0; i < sizeof(data); ++i)
        data[i] = 0;
    data[0] = 1;
    data[1] = 1;
    data[2] = 6;
    put_ipv4(data + 4, client->xid);
    unsigned long elapsed = now - client->started;
    if (elapsed > UINT16_MAX)
        elapsed = UINT16_MAX;
    data[8] = elapsed >> 8;
    data[9] = elapsed;
    if (client->phase == SELECTING || client->phase == REQUESTING)
        data[10] = 0x80;
    else
        put_ipv4(data + 12, client->lease.address);
    for (unsigned i = 0; i < 6; ++i)
        data[28 + i] = client->mac[i];
    put_ipv4(data + 236, 0x63825363);

    unsigned offset = DHCP_OPTIONS;
    data[offset++] = DHCP_OPT_TYPE;
    data[offset++] = 1;
    data[offset++] = client->phase == SELECTING ? DHCP_DISCOVER : DHCP_REQUEST;
    data[offset++] = DHCP_OPT_CLIENT_ID;
    data[offset++] = 7;
    data[offset++] = 1;
    for (unsigned i = 0; i < 6; ++i)
        data[offset++] = client->mac[i];
    if (client->phase == REQUESTING) {
        data[offset++] = DHCP_OPT_ADDRESS;
        data[offset++] = 4;
        put_ipv4(data + offset, client->offer.address);
        offset += 4;
        data[offset++] = DHCP_OPT_SERVER;
        data[offset++] = 4;
        put_ipv4(data + offset, client->offer.server);
        offset += 4;
    }
    data[offset++] = DHCP_OPT_PARAMETERS;
    data[offset++] = 5;
    data[offset++] = DHCP_OPT_MASK;
    data[offset++] = DHCP_OPT_ROUTER;
    data[offset++] = DHCP_OPT_DNS;
    data[offset++] = DHCP_OPT_RENEW;
    data[offset++] = DHCP_OPT_REBIND;
    data[offset] = DHCP_OPT_END;

    struct solin_sockaddr_in peer = {SOLIN_AF_INET, DHCP_SERVER_PORT, UINT32_MAX};
    if (client->phase == RENEWING)
        peer.address = client->lease.server;
    if (sendto(client->fd, data, sizeof(data), &peer) == sizeof(data) &&
        client->phase != SELECTING && !client->requested) {
        client->first_request = now;
        client->requested = true;
    }
}

static uint32_t next_random(struct dhcp_client *client)
{
    uint32_t value = client->random;
    value ^= value << 13;
    value ^= value >> 17;
    value ^= value << 5;
    client->random = value;
    return value;
}

static void start_exchange(struct dhcp_client *client, enum dhcp_phase phase, unsigned long now)
{
    client->phase = phase;
    client->xid = next_random(client);
    client->started = client->next_send = now;
    client->attempts = 0;
    client->retry = 4;
    client->requested = false;
}

static bool clear_lease(struct dhcp_client *client)
{
    client->lease = (struct dhcp_lease){0};
    long result = solin_ipv4_configure(0, 0, 0);
    return write_resolv_conf(0) && result == 0;
}

static bool apply_lease(const struct dhcp_lease *next, const struct dhcp_lease *old)
{
    bool changed = next->address != old->address || next->mask != old->mask ||
                   next->gateway != old->gateway;
    if (changed && solin_ipv4_configure(next->address, next->mask, next->gateway) < 0)
        return false;
    if (next->dns != old->dns && !write_resolv_conf(next->dns)) {
        if (changed)
            solin_ipv4_configure(old->address, old->mask, old->gateway);
        return false;
    }
    return true;
}

static void accept_lease(struct dhcp_client *client, struct dhcp_reply *reply, unsigned long now)
{
    const struct dhcp_lease *expected = client->phase == REQUESTING ? &client->offer : &client->lease;
    struct dhcp_lease *lease = &reply->lease;
    if (client->phase != REQUESTING && !lease->address)
        lease->address = expected->address;
    if (!lease->mask)
        lease->mask = expected->mask;
    if (lease->address != expected->address || !reply->duration)
        return;

    unsigned long expires = client->first_request + reply->duration;
    if (reply->duration == UINT32_MAX)
        expires = ~0UL;
    if (now >= expires || !apply_lease(lease, &client->lease))
        return;

    unsigned renew = reply->renew;
    unsigned rebind = reply->rebind;
    if (!renew)
        renew = reply->duration / 2;
    if (!rebind)
        rebind = (uint64_t)reply->duration * 7 / 8;
    if (renew >= rebind || rebind >= reply->duration) {
        renew = reply->duration / 2;
        rebind = (uint64_t)reply->duration * 7 / 8;
    }
    /* With whole-second uptime, leases shorter than three seconds have
       no room for both transitions before expiration. */
    if (reply->duration < 3) {
        renew = 1;
        rebind = reply->duration;
    }
    client->lease = *lease;
    client->phase = BOUND;
    client->expires_at = expires;
    client->renew_at = client->first_request + renew;
    client->rebind_at = client->first_request + rebind;
    if (expires == ~0UL)
        client->renew_at = expires;
}

static void handle_reply(struct dhcp_client *client, const uint8_t *data,
                         unsigned length, unsigned long now)
{
    if (client->phase == BOUND || (client->lease.address && now >= client->expires_at))
        return;
    struct dhcp_reply reply = {0};
    if (!parse_reply(client, data, length, &reply))
        return;
    if (client->phase == SELECTING) {
        if (reply.type == DHCP_OFFER && unicast(reply.lease.address)) {
            client->offer = reply.lease;
            client->phase = REQUESTING;
            client->attempts = 0;
            client->retry = 4;
            client->next_send = now;
        }
        return;
    }
    if (!client->requested)
        return;
    if ((client->phase == REQUESTING && reply.lease.server != client->offer.server) ||
        (client->phase == RENEWING && reply.lease.server != client->lease.server))
        return;
    if (reply.type == DHCP_ACK)
        accept_lease(client, &reply, now);
    else if (reply.type == DHCP_NAK) {
        clear_lease(client);
        start_exchange(client, SELECTING, now);
        client->next_send += 4;
    }
}

static unsigned long next_action(struct dhcp_client *client, unsigned long now)
{
    if (client->lease.address && now >= client->expires_at) {
        clear_lease(client);
        start_exchange(client, SELECTING, now);
    }
    if (client->phase == BOUND) {
        if (now < client->renew_at)
            return client->renew_at;
        start_exchange(client, RENEWING, now);
    }
    if (client->phase == RENEWING && now >= client->rebind_at)
        start_exchange(client, REBINDING, now);
    if (now >= client->next_send) {
        if (client->phase == REQUESTING && client->attempts == 4)
            start_exchange(client, SELECTING, now);
        send_request(client, now);
        ++client->attempts;
        if (client->phase == RENEWING || client->phase == REBINDING) {
            unsigned long limit = client->phase == RENEWING ? client->rebind_at : client->expires_at;
            unsigned long retry = (limit - now) / 2;
            client->next_send = now + (retry < 60 ? 60 : retry);
        } else {
            unsigned retry = client->retry - 1 + next_random(client) % 3;
            client->next_send = now + (retry > 64 ? 64 : retry);
            if (client->retry < 64)
                client->retry *= 2;
        }
    }
    if (client->phase == RENEWING && client->rebind_at < client->next_send)
        return client->rebind_at;
    if (client->phase == REBINDING && client->expires_at < client->next_send)
        return client->expires_at;
    return client->next_send;
}

int main(int argc, char **argv)
{
    bool managed = argc == 2 && network_word_equal(argv[1], "--managed");
    if (argc != 1 && !managed) {
        write_string(2, "Usage: dhcp\n");
        return 1;
    }
    struct solin_ipv4_config config;
    if (solin_ipv4_status(&config) < 0 || !config.present) {
        write_string(2, "dhcp: No network interface.\n");
        return 1;
    }
    int fd = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, SOLIN_IPPROTO_DHCP);
    const struct solin_sockaddr_in local = {SOLIN_AF_INET, DHCP_CLIENT_PORT, SOLIN_INADDR_ANY};
    if (fd < 0 || bind(fd, &local) < 0) {
        write_string(2, "dhcp: Could not bind the DHCP client socket.\n");
        return 1;
    }
    if (managed) {
        struct static_config settings = {0};
        if (read_network_config(&settings) != NETWORK_DHCP)
            return 0;
    }
    static struct dhcp_client client;
    client.fd = fd;
    unsigned long now = system_uptime();
    client.random = 2166136261U ^ (uint32_t)now;
    for (unsigned i = 0; i < 6; ++i) {
        client.mac[i] = config.mac[i];
        client.random = (client.random ^ config.mac[i]) * 16777619U;
    }
    if (!client.random)
        client.random = 1;
    if (!clear_lease(&client)) {
        write_string(2, "dhcp: Could not clear the interface configuration.\n");
        return 1;
    }
    start_exchange(&client, SELECTING, now);

    uint8_t data[SOLIN_UDP_MAX_PAYLOAD];
    for (;;) {
        now = system_uptime();
        unsigned long deadline = next_action(&client, now);
        now = system_uptime();
        if (deadline <= now)
            continue;
        unsigned long delay = deadline - now;
        unsigned timeout = delay > UINT32_MAX / 1000 ? UINT32_MAX : delay * 1000;
        struct solin_sockaddr_in peer;
        long length = recvfrom_timeout(fd, data, sizeof(data), &peer, timeout);
        if (length == SOLIN_NET_TIMED_OUT)
            continue;
        if (length < 0) {
            clear_lease(&client);
            write_string(2, "dhcp: Could not receive a DHCP reply.\n");
            return 1;
        }
        if (peer.family == SOLIN_AF_INET && peer.port == DHCP_SERVER_PORT)
            handle_reply(&client, data, length, system_uptime());
    }
}
