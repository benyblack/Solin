#ifndef SOLIN_UDP_TOOLS_H
#define SOLIN_UDP_TOOLS_H

#include "socket-tools.h"

static inline bool udp_parse_port(const char *text, uint16_t *port)
{
    return socket_parse_port(text, port);
}

#endif
