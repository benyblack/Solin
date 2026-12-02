#ifndef SOLIN_DNS_H
#define SOLIN_DNS_H

#include "ipv4_text.h"
#include "net_abi.h"

#define DNS_MAX_HOST_TEXT 254

enum {
    DNS_HEADER_SIZE = 12,
    DNS_MAX_NAME = 255,
    DNS_CLASS_IN = 1,
    DNS_TYPE_A = 1,
    DNS_TYPE_CNAME = 5,
    DNS_MAX_ALIASES = 8,
    DNS_WAIT_MS = 2000,
};

enum dns_result {
    DNS_OK,
    DNS_INVALID_NAME,
    DNS_NO_SERVER,
    DNS_NETWORK_ERROR,
    DNS_TIMEOUT,
    DNS_HOST_NOT_FOUND,
    DNS_NO_ADDRESS,
    DNS_SERVER_ERROR,
    DNS_BAD_REPLY,
    DNS_UNRELATED,
};

static inline unsigned dns_read16(const uint8_t *bytes)
{
    return ((unsigned)bytes[0] << 8) | bytes[1];
}

static inline uint8_t dns_lower(uint8_t letter)
{
    return letter >= 'A' && letter <= 'Z' ? letter + ('a' - 'A') : letter;
}

static inline bool dns_alphanumeric(uint8_t letter)
{
    return (letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9');
}

static unsigned dns_encode_name(const char *text, uint8_t name[DNS_MAX_NAME])
{
    unsigned size = 0;
    while (*text) {
        unsigned start = size++;
        unsigned label = 0;
        while (*text && *text != '.') {
            uint8_t letter = dns_lower((uint8_t)*text++);
            if (label == 63 || size >= DNS_MAX_NAME - 1 ||
                (!dns_alphanumeric(letter) && (letter != '-' || !label)))
                return 0;
            name[size++] = letter;
            ++label;
        }
        if (!label || name[size - 1] == '-')
            return 0;
        name[start] = label;
        if (*text == '.')
            ++text;
    }
    if (!size)
        return 0;
    name[size++] = 0;
    return size;
}

static bool dns_config_space(char byte)
{
    return byte == ' ' || byte == '\t' || byte == '\r';
}

static uint32_t dns_nameserver(void)
{
    char config[1024];
    long size = file_read("/etc/resolv.conf", config, sizeof(config));
    if (size <= 0)
        return 0;

    const char *line = config;
    const char *end = config + size;
    const char directive[] = "nameserver";
    while (line < end) {
        const char *p = line;
        while (line < end && *line != '\n')
            ++line;
        const char *line_end = line;
        if (line < end)
            ++line;
        while (p < line_end && dns_config_space(*p))
            ++p;
        unsigned word = 0;
        while (p < line_end && directive[word] && *p == directive[word]) {
            ++p;
            ++word;
        }
        if (directive[word] || p == line_end || !dns_config_space(*p))
            continue;
        while (p < line_end && dns_config_space(*p))
            ++p;
        char ip[16];
        unsigned length = 0;
        while (p < line_end && length < sizeof(ip) - 1 &&
               ((*p >= '0' && *p <= '9') || *p == '.'))
            ip[length++] = *p++;
        ip[length] = '\0';
        while (p < line_end && dns_config_space(*p))
            ++p;
        uint32_t address;
        if ((p == line_end || *p == '#') && parse_ipv4(ip, &address) && address)
            return address;
    }
    return 0;
}

/* Expand names in wire format so label boundaries survive comparison. A
   compression pointer must refer to an earlier name, which also bounds walks. */
static unsigned dns_decode_name(const uint8_t *packet, unsigned size, unsigned *offset,
                                uint8_t name[DNS_MAX_NAME])
{
    unsigned pos = *offset;
    unsigned length = 0;
    unsigned next = 0;
    unsigned pointer_limit = pos;
    while (pos < size) {
        unsigned label = packet[pos++];
        if ((label & 0xc0) == 0xc0) {
            if (pos == size)
                return 0;
            unsigned target = ((label & 0x3f) << 8) | packet[pos++];
            if (target < DNS_HEADER_SIZE || target >= pointer_limit)
                return 0;
            if (!next)
                next = pos;
            pointer_limit = target;
            pos = target;
            continue;
        }
        if (label > 63 || label > size - pos || length + label >= DNS_MAX_NAME)
            return 0;
        name[length++] = label;
        if (!label) {
            *offset = next ? next : pos;
            return length;
        }
        for (unsigned i = 0; i < label; ++i)
            name[length++] = dns_lower(packet[pos++]);
    }
    return 0;
}

static bool dns_same_name(const uint8_t *a, unsigned a_size, const uint8_t *b, unsigned b_size)
{
    if (a_size != b_size)
        return false;
    for (unsigned i = 0; i < a_size; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

struct dns_record {
    uint8_t name[DNS_MAX_NAME];
    unsigned name_size;
    unsigned type, class;
    unsigned data, end;
};

static bool dns_read_record(const uint8_t *packet, unsigned size, unsigned *offset,
                            struct dns_record *record)
{
    unsigned pos = *offset;
    record->name_size = dns_decode_name(packet, size, &pos, record->name);
    if (!record->name_size || size - pos < 10)
        return false;
    record->type = dns_read16(packet + pos);
    record->class = dns_read16(packet + pos + 2);
    unsigned length = dns_read16(packet + pos + 8);
    record->data = pos + 10;
    if (length > size - record->data)
        return false;
    record->end = record->data + length;
    *offset = record->end;
    return true;
}

static enum dns_result dns_find_address(const uint8_t *packet, unsigned size, unsigned answers,
                                        unsigned answers_offset, uint8_t target[DNS_MAX_NAME],
                                        unsigned target_size, uint32_t *address)
{
    for (unsigned depth = 0; depth <= DNS_MAX_ALIASES; ++depth) {
        struct dns_record record;
        uint8_t alias[DNS_MAX_NAME];
        unsigned alias_size = 0;
        unsigned pos = answers_offset;
        for (unsigned i = 0; i < answers; ++i) {
            if (!dns_read_record(packet, size, &pos, &record))
                return DNS_BAD_REPLY;
            if (record.class != DNS_CLASS_IN ||
                !dns_same_name(target, target_size, record.name, record.name_size))
                continue;
            const uint8_t *data = packet + record.data;
            if (record.type == DNS_TYPE_A) {
                if (record.end - record.data != 4)
                    return DNS_BAD_REPLY;
                *address = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                           ((uint32_t)data[2] << 8) | data[3];
                return DNS_OK;
            }
            if (record.type == DNS_TYPE_CNAME) {
                unsigned alias_end = record.data;
                alias_size = dns_decode_name(packet, size, &alias_end, alias);
                if (!alias_size || alias_end != record.end)
                    return DNS_BAD_REPLY;
            }
        }
        if (!alias_size)
            return DNS_NO_ADDRESS;
        for (unsigned i = 0; i < alias_size; ++i)
            target[i] = alias[i];
        target_size = alias_size;
    }
    return DNS_BAD_REPLY;
}

static enum dns_result dns_parse_reply(const uint8_t *packet, unsigned size, unsigned id,
                                       const uint8_t *query_name, unsigned query_size,
                                       uint32_t *address)
{
    if (size < DNS_HEADER_SIZE || dns_read16(packet) != id ||
        (packet[2] & 0xf8) != 0x80 || dns_read16(packet + 4) != 1)
        return DNS_UNRELATED;
    uint8_t name[DNS_MAX_NAME];
    unsigned pos = DNS_HEADER_SIZE;
    unsigned name_size = dns_decode_name(packet, size, &pos, name);
    if (!dns_same_name(name, name_size, query_name, query_size) || size - pos < 4 ||
        dns_read16(packet + pos) != DNS_TYPE_A || dns_read16(packet + pos + 2) != DNS_CLASS_IN)
        return DNS_UNRELATED;

    if (packet[2] & 2)
        return DNS_BAD_REPLY;
    unsigned answers_offset = pos + 4;
    unsigned answers = dns_read16(packet + 6);
    unsigned records = answers + dns_read16(packet + 8) + dns_read16(packet + 10);
    struct dns_record record;
    pos = answers_offset;
    for (unsigned i = 0; i < records; ++i)
        if (!dns_read_record(packet, size, &pos, &record))
            return DNS_BAD_REPLY;
    if (pos != size)
        return DNS_BAD_REPLY;

    unsigned rcode = packet[3] & 15;
    if (rcode == 3)
        return DNS_HOST_NOT_FOUND;
    if (rcode)
        return DNS_SERVER_ERROR;
    return dns_find_address(packet, size, answers, answers_offset, name, name_size, address);
}

static unsigned dns_query_id(const uint8_t *name, unsigned size)
{
    uint32_t id = (uint32_t)system_uptime();
    struct solin_process_info info;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX && process_info(i, &info) == 1; ++i)
        if (info.state == SOLIN_PROCESS_RUNNING) {
            id ^= (uint32_t)info.pid;
            break;
        }
    for (unsigned i = 0; i < size; ++i)
        id = (id ^ name[i]) * 16777619;
    return (id ^ (id >> 16)) & 0xffff;
}

static enum dns_result dns_wait_reply(int fd, uint32_t server, unsigned id,
                                      const uint8_t *name, unsigned name_size, uint32_t *address)
{
    uint8_t packet[SOLIN_UDP_MAX_PAYLOAD];
    long deadline = system_uptime() + DNS_WAIT_MS / 1000;
    for (;;) {
        /* Uptime is rounded down to seconds. Reuse an absolute deadline so
           unrelated datagrams cannot indefinitely extend the two-second wait. */
        long remaining_ms = (deadline - system_uptime()) * 1000;
        if (remaining_ms <= 0)
            return DNS_TIMEOUT;
        struct solin_sockaddr_in peer;
        long size = recvfrom_timeout(fd, packet, sizeof(packet), &peer, remaining_ms);
        if (size == SOLIN_NET_TIMED_OUT)
            return DNS_TIMEOUT;
        if (size < 0)
            return DNS_NETWORK_ERROR;
        if (peer.family != SOLIN_AF_INET || peer.port != 53 || peer.address != server)
            continue;
        enum dns_result result = dns_parse_reply(packet, size, id, name, name_size, address);
        if (result != DNS_UNRELATED)
            return result;
    }
}

static enum dns_result dns_resolve_ipv4(const char *host, uint32_t *address)
{
    if (parse_ipv4(host, address))
        return DNS_OK;

    uint8_t query[DNS_HEADER_SIZE + DNS_MAX_NAME + 4];
    uint8_t *name = query + DNS_HEADER_SIZE;
    unsigned name_size = dns_encode_name(host, name);
    if (!name_size)
        return DNS_INVALID_NAME;
    struct solin_sockaddr_in server = {SOLIN_AF_INET, 53, dns_nameserver()};
    if (!server.address)
        return DNS_NO_SERVER;
    unsigned id = dns_query_id(name, name_size);
    for (unsigned i = 0; i < DNS_HEADER_SIZE; ++i)
        query[i] = 0;
    query[0] = id >> 8;
    query[1] = id;
    query[2] = 1; /* Recursion Desired */
    query[5] = 1; /* One question */
    uint8_t *question = name + name_size;
    question[0] = 0;
    question[1] = DNS_TYPE_A;
    question[2] = 0;
    question[3] = DNS_CLASS_IN;
    unsigned query_size = DNS_HEADER_SIZE + name_size + 4;

    int fd = socket(SOLIN_AF_INET, SOLIN_SOCK_DGRAM, SOLIN_IPPROTO_UDP);
    if (fd < 0)
        return DNS_NETWORK_ERROR;
    enum dns_result result = DNS_NETWORK_ERROR;
    if (sendto(fd, query, query_size, &server) == query_size)
        result = dns_wait_reply(fd, server.address, id, name, name_size, address);
    fd_close(fd);
    return result;
}

static void dns_print_error(const char *command, enum dns_result result)
{
    const char *message;
    switch (result) {
    case DNS_INVALID_NAME: message = "Invalid hostname.\n"; break;
    case DNS_NO_SERVER: message = "Configure an IPv4 nameserver in /etc/resolv.conf.\n"; break;
    case DNS_NETWORK_ERROR: message = "Could not reach the DNS server.\n"; break;
    case DNS_TIMEOUT: message = "DNS query timed out.\n"; break;
    case DNS_HOST_NOT_FOUND: message = "Host not found.\n"; break;
    case DNS_NO_ADDRESS: message = "Host has no IPv4 address.\n"; break;
    case DNS_SERVER_ERROR: message = "DNS server returned an error.\n"; break;
    default: message = "Invalid DNS reply.\n"; break;
    }
    write_string(2, command);
    write_string(2, ": ");
    write_string(2, message);
}

#endif
