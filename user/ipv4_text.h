#ifndef SOLIN_IPV4_TEXT_H
#define SOLIN_IPV4_TEXT_H

#include <stdint.h>
#include "stream.h"

static inline bool parse_ipv4(const char *text, uint32_t *address)
{
    uint32_t value = 0;
    for (unsigned part = 0; part < 4; ++part) {
        unsigned octet = 0, digits = 0;
        while (*text >= '0' && *text <= '9') {
            octet = octet * 10 + (*text++ - '0');
            if (++digits > 3 || octet > 255)
                return false;
        }
        if (!digits || *text != (part < 3 ? '.' : '\0'))
            return false;
        value = (value << 8) | octet;
        if (part < 3)
            ++text;
    }
    *address = value;
    return true;
}

static inline char *format_ipv4(char *end, uint32_t address)
{
    char *start = end;
    for (unsigned part = 0; part < 4; ++part) {
        if (part)
            *--start = '.';
        start = format_unsigned(start, address & 255);
        address >>= 8;
    }
    return start;
}

static inline bool write_ipv4(int fd, uint32_t address)
{
    char buffer[15];
    char *end = buffer + sizeof(buffer);
    char *start = format_ipv4(end, address);
    return write_all(fd, start, end - start);
}

#endif
