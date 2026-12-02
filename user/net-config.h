#ifndef SOLIN_NET_CONFIG_H
#define SOLIN_NET_CONFIG_H

#include "ipv4_text.h"

struct static_config {
    uint32_t address, mask, gateway, dns;
};

enum network_mode {
    NETWORK_MISSING,
    NETWORK_UNREADABLE,
    NETWORK_INVALID,
    NETWORK_STATIC,
    NETWORK_DHCP,
};

static inline bool network_word_equal(const char *left, const char *right)
{
    while (*left && *left == *right) {
        ++left;
        ++right;
    }
    return *left == *right;
}

static inline unsigned network_split_line(char *line, unsigned length, char *words[], unsigned max_words)
{
    bool at_word = false, ended = false;
    unsigned count = 0;
    for (unsigned i = 0; i < length; ++i) {
        char ch = line[i];
        if (ch == '\r' || ch == '\n')
            ended = true;
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            line[i] = '\0';
            at_word = false;
        } else if (!ch || ended) {
            return 0;
        } else if (!at_word) {
            if (count == max_words)
                return 0;
            words[count++] = &line[i];
            at_word = true;
        }
    }
    line[length] = '\0';
    return count;
}

static inline bool network_parse_static(char *words[], unsigned count, struct static_config *config)
{
    if (count < 3 || !network_word_equal(words[0], "static") ||
        !parse_ipv4(words[1], &config->address) || !config->address ||
        !parse_ipv4(words[2], &config->mask) || !config->mask ||
        (count >= 4 && !parse_ipv4(words[3], &config->gateway)) ||
        (count >= 5 && !parse_ipv4(words[4], &config->dns)))
        return false;

    unsigned dns_first = config->dns >> 24;
    return !config->dns || (dns_first && dns_first != 127 && dns_first < 224);
}

static inline enum network_mode read_network_config(struct static_config *config)
{
    char line[128];
    long length = file_read("/etc/network.conf", line, sizeof(line) - 1);
    if (length == SOLIN_FILE_MISSING || length == SOLIN_FILE_PARENT_MISSING)
        return NETWORK_MISSING;
    if (length == SOLIN_FILE_BUFFER_SMALL)
        return NETWORK_INVALID;
    if (length < 0)
        return NETWORK_UNREADABLE;

    char *words[5];
    unsigned count = network_split_line(line, length, words, 5);
    if (count == 1 && network_word_equal(words[0], "dhcp"))
        return NETWORK_DHCP;

    *config = (struct static_config){0};
    return network_parse_static(words, count, config) ? NETWORK_STATIC : NETWORK_INVALID;
}

static inline bool write_resolv_conf(uint32_t address)
{
    static const char path[] = "/etc/resolv.conf";
    static const char prefix[] = "nameserver ";
    char line[sizeof(prefix) - 1 + 15 + 1];
    char *end = line + sizeof(line);
    char *start = end;
    if (address) {
        *--start = '\n';
        start = format_ipv4(start, address) - (sizeof(prefix) - 1);
        for (unsigned i = 0; i < sizeof(prefix) - 1; ++i)
            start[i] = prefix[i];
    }

    char previous[sizeof(line)];
    long length = end - start;
    long existing = file_read(path, previous, sizeof(previous));
    if (existing == length) {
        long i = 0;
        while (i < length && previous[i] == start[i])
            ++i;
        if (i == length)
            return true;
    } else if (!length && existing == SOLIN_FILE_MISSING) {
        return true;
    }
    return file_write(path, start, length, 0) == length;
}

#endif
