#ifndef SOLIN_SOCKET_TOOLS_H
#define SOLIN_SOCKET_TOOLS_H

#include <stdbool.h>
#include "api.h"

static inline bool socket_parse_port(const char *text, uint16_t *port)
{
    unsigned value = 0;
    while (*text >= '0' && *text <= '9') {
        value = value * 10 + (*text++ - '0');
        if (value > 65535)
            return false;
    }
    if (*text || !value)
        return false;
    *port = value;
    return true;
}

#endif
