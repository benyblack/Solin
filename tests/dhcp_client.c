/* Run with cc -std=c11 -Wall -Wextra -Werror -Iinclude tests/dhcp_client.c. */
#include <assert.h>
#include <string.h>

#define main dhcp_main
#define socket mock_socket
#define bind mock_bind
#define sendto mock_sendto
#include "../user/dhcp.c"
#undef sendto
#undef bind
#undef socket
#undef main

#define CLIENT 0x0a000002U
#define SERVER 0x0a000001U
#define OTHER_SERVER 0x0a000003U
#define MASK 0xffffff00U
#define DNS 0xc0000235U
#define OTHER_DNS 0xc0000236U

static struct solin_ipv4_config applied = {.mac = {0x52, 0x54, 0, 0x53, 0, 1}, .present = 1};
static char resolver[64];
static const char *network_config;
static long bind_result = SOLIN_NET_ADDRESS_IN_USE;
static unsigned configure_count;
static uint8_t sent[DHCP_MIN_PACKET];
static unsigned sent_count;
static struct solin_sockaddr_in destination;

long mock_socket(unsigned family, unsigned type, unsigned protocol)
{
    assert(family == SOLIN_AF_INET && type == SOLIN_SOCK_DGRAM && protocol == SOLIN_IPPROTO_DHCP);
    return 3;
}

long mock_bind(int fd, const struct solin_sockaddr_in *local)
{
    assert(fd == 3 && local->family == SOLIN_AF_INET && local->port == 68 && !local->address);
    return bind_result;
}

long mock_sendto(int fd, const void *buf, unsigned long bytes, const struct solin_sockaddr_in *peer)
{
    assert(fd == 3 && bytes == sizeof(sent));
    memcpy(sent, buf, bytes);
    destination = *peer;
    ++sent_count;
    return bytes;
}

long recvfrom_timeout(int fd, void *data, unsigned long cap, struct solin_sockaddr_in *peer,
                      unsigned timeout_ms)
{
    (void)fd;
    (void)data;
    (void)cap;
    (void)peer;
    (void)timeout_ms;
    assert(0);
    return SOLIN_NET_TIMED_OUT;
}

long fd_write(int fd, const void *data, unsigned long bytes)
{
    assert(fd == 2 && data);
    return bytes;
}

long system_uptime(void)
{
    return 0;
}

long solin_ipv4_configure(unsigned address, unsigned mask, unsigned gateway)
{
    if (address && mask != MASK)
        return SOLIN_NET_INVALID;
    applied.address = address;
    applied.mask = mask;
    applied.gateway = gateway;
    applied.configured = address != 0;
    ++configure_count;
    return 0;
}

long solin_ipv4_status(struct solin_ipv4_config *config)
{
    *config = applied;
    return 0;
}

long file_read(const char *path, void *data, unsigned long cap)
{
    const char *contents = resolver;
    if (strcmp(path, "/etc/network.conf") == 0)
        contents = network_config;
    else
        assert(strcmp(path, "/etc/resolv.conf") == 0);
    if (!contents)
        return SOLIN_FILE_MISSING;
    unsigned long bytes = strlen(contents);
    if (bytes > cap)
        return SOLIN_FILE_BUFFER_SMALL;
    memcpy(data, contents, bytes);
    return bytes;
}

long file_write(const char *path, const void *data, unsigned long bytes, unsigned long flags)
{
    assert(strcmp(path, "/etc/resolv.conf") == 0 && !flags && bytes < sizeof(resolver));
    memcpy(resolver, data, bytes);
    resolver[bytes] = '\0';
    return bytes;
}

static void check_request(uint32_t xid, unsigned type, uint32_t target, uint32_t ciaddr,
                          uint32_t requested, uint32_t server)
{
    assert(destination.family == SOLIN_AF_INET && destination.port == 67 && destination.address == target);
    assert(sent[0] == 1 && sent[1] == 1 && sent[2] == 6 && (sent[10] == (ciaddr ? 0 : 0x80)));
    assert(read_ipv4(sent + 4) == xid && read_ipv4(sent + 12) == ciaddr);
    assert(!memcmp(sent + 28, applied.mac, sizeof(applied.mac)));
    assert(read_ipv4(sent + 236) == 0x63825363);
    unsigned found = 0;
    for (unsigned offset = 240; sent[offset] != 255; ) {
        unsigned code = sent[offset++];
        unsigned length = sent[offset++];
        assert(offset + length < sizeof(sent));
        if (code == 50) {
            assert(length == 4 && read_ipv4(sent + offset) == requested);
            found |= 1;
        } else if (code == 54) {
            assert(length == 4 && read_ipv4(sent + offset) == server);
            found |= 2;
        } else if (code == 53) {
            assert(length == 1 && sent[offset] == type);
            found |= 4;
        }
        offset += length;
    }
    assert(found == (requested ? 7 : 4));
}

static unsigned option32(uint8_t *data, unsigned option, uint32_t value)
{
    data[0] = option;
    data[1] = 4;
    put_ipv4(data + 2, value);
    return 6;
}

static unsigned make_reply(uint8_t *data, const struct dhcp_client *client, unsigned type,
                           uint32_t server, uint32_t dns, uint32_t duration,
                           uint32_t renew, uint32_t rebind)
{
    memset(data, 0, DHCP_MIN_PACKET);
    data[0] = 2;
    data[1] = 1;
    data[2] = 6;
    put_ipv4(data + 4, client->xid);
    if (type != DHCP_NAK)
        put_ipv4(data + 16, CLIENT);
    memcpy(data + 28, client->mac, sizeof(client->mac));
    put_ipv4(data + 236, 0x63825363);
    data[240] = 53;
    data[241] = 1;
    data[242] = type;
    unsigned offset = 243;
    offset += option32(data + offset, 54, server);
    if (type != DHCP_NAK) {
        offset += option32(data + offset, 1, MASK);
        offset += option32(data + offset, 3, SERVER);
        offset += option32(data + offset, 6, dns);
        offset += option32(data + offset, 51, duration);
        offset += option32(data + offset, 58, renew);
        offset += option32(data + offset, 59, rebind);
    }
    data[offset++] = 255;
    return offset;
}

int main(void)
{
    struct dhcp_client client = {.fd = 3, .random = 1234};
    memcpy(client.mac, applied.mac, sizeof(client.mac));
    start_exchange(&client, SELECTING, 10);
    assert(next_action(&client, 10) > 10);
    uint32_t xid = client.xid;
    check_request(xid, DHCP_DISCOVER, UINT32_MAX, 0, 0, 0);

    uint8_t reply[DHCP_MIN_PACKET];
    unsigned length = make_reply(reply, &client, DHCP_OFFER, SERVER, DNS, 20, 6, 15);
    handle_reply(&client, reply, length - 2, 10);
    assert(client.phase == SELECTING);
    reply[28] ^= 0xff;
    handle_reply(&client, reply, length, 10);
    assert(client.phase == SELECTING);
    reply[28] ^= 0xff;
    reply[4] ^= 0xff;
    handle_reply(&client, reply, length, 10);
    assert(client.phase == SELECTING);
    reply[4] ^= 0xff;
    handle_reply(&client, reply, length, 10);
    assert(client.phase == REQUESTING && !applied.address);
    assert(next_action(&client, 10) > 10);
    check_request(xid, DHCP_REQUEST, UINT32_MAX, 0, CLIENT, SERVER);

    length = make_reply(reply, &client, DHCP_ACK, OTHER_SERVER, DNS, 20, 6, 15);
    handle_reply(&client, reply, length, 10);
    assert(client.phase == REQUESTING && !applied.address);
    length = make_reply(reply, &client, DHCP_ACK, SERVER, DNS, 20, 6, 15);
    handle_reply(&client, reply, length, 11);
    assert(client.phase == BOUND && client.expires_at == 30);
    assert(applied.address == CLIENT && applied.mask == MASK && applied.gateway == SERVER);
    assert(!strcmp(resolver, "nameserver 192.0.2.53\n"));
    assert(next_action(&client, 11) == 16);
    assert(dhcp_main(1, NULL) == 1 && applied.address == CLIENT && configure_count == 1);
    bind_result = 0;
    network_config = "static 10.0.0.2 255.255.255.0 10.0.0.1 192.0.2.53\n";
    char *args[] = {"dhcp", "--managed"};
    assert(dhcp_main(2, args) == 0 && applied.address == CLIENT && configure_count == 1);
    assert(!strcmp(resolver, "nameserver 192.0.2.53\n"));

    assert(next_action(&client, 16) > 16);
    assert(client.phase == RENEWING && client.xid != xid);
    check_request(client.xid, DHCP_REQUEST, SERVER, CLIENT, 0, 0);
    length = make_reply(reply, &client, DHCP_NAK, OTHER_SERVER, 0, 0, 0, 0);
    handle_reply(&client, reply, length, 17);
    assert(client.phase == RENEWING && applied.address == CLIENT);
    length = make_reply(reply, &client, DHCP_ACK, SERVER, OTHER_DNS, 8, 2, 5);
    handle_reply(&client, reply, length, 17);
    assert(client.phase == BOUND && client.expires_at == 24);
    assert(configure_count == 1 && !strcmp(resolver, "nameserver 192.0.2.54\n"));

    assert(next_action(&client, 18) == 21);
    xid = client.xid;
    check_request(xid, DHCP_REQUEST, SERVER, CLIENT, 0, 0);
    assert(next_action(&client, 21) == 24);
    assert(client.phase == REBINDING && client.xid != xid);
    check_request(client.xid, DHCP_REQUEST, UINT32_MAX, CLIENT, 0, 0);
    length = make_reply(reply, &client, DHCP_ACK, OTHER_SERVER, DNS, 4, 1, 3);
    handle_reply(&client, reply, length, 22);
    assert(client.phase == BOUND && client.expires_at == 25);
    assert(configure_count == 1 && !strcmp(resolver, "nameserver 192.0.2.53\n"));
    assert(next_action(&client, 22) == 24);
    check_request(client.xid, DHCP_REQUEST, OTHER_SERVER, CLIENT, 0, 0);
    assert(next_action(&client, 24) == 25);
    xid = client.xid;
    length = make_reply(reply, &client, DHCP_ACK, OTHER_SERVER, DNS, 8, 2, 5);
    handle_reply(&client, reply, length, 25);
    assert(client.phase == REBINDING && client.expires_at == 25);
    assert(next_action(&client, 25) > 25);
    assert(client.phase == SELECTING && client.xid != xid && !applied.address && !resolver[0]);
    check_request(client.xid, DHCP_DISCOVER, UINT32_MAX, 0, 0, 0);

    length = make_reply(reply, &client, DHCP_OFFER, OTHER_SERVER, DNS, 12, 0, 0);
    handle_reply(&client, reply, length, 25);
    assert(next_action(&client, 25) > 25);
    length = make_reply(reply, &client, DHCP_ACK, OTHER_SERVER, DNS, 12, 0, 0);
    handle_reply(&client, reply, length, 25);
    assert(next_action(&client, 25) == 31);
    assert(next_action(&client, 31) > 31);
    check_request(client.xid, DHCP_REQUEST, OTHER_SERVER, CLIENT, 0, 0);
    length = make_reply(reply, &client, DHCP_NAK, OTHER_SERVER, 0, 0, 0, 0);
    handle_reply(&client, reply, length, 31);
    assert(client.phase == SELECTING && !applied.address && !resolver[0]);
    unsigned before = sent_count;
    assert(next_action(&client, 34) == 35 && sent_count == before);
    assert(next_action(&client, 35) > 35 && sent_count == before + 1);
    return 0;
}
