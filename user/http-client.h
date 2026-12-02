#ifndef SOLIN_HTTP_CLIENT_H
#define SOLIN_HTTP_CLIENT_H

#include "http-tools.h"
#include "socket-tools.h"

static const char *parse_url(const char *url, char *host, unsigned capacity, unsigned *host_size,
                             uint16_t *port)
{
    if (!http_prefix(url, "http://"))
        return 0;
    url += sizeof("http://") - 1;
    unsigned size = 0;
    while (url[size] && url[size] != '/') {
        if (size + 1 >= capacity)
            return 0;
        host[size] = url[size];
        ++size;
    }
    host[size] = '\0';
    const char *path = url + size;
    if (*path != '/')
        return 0;
    unsigned path_size = 0;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p)
        if (*p <= ' ' || *p >= 127 || *p == '#' || ++path_size >= HTTP_LINE_SIZE - 16)
            return 0;

    char *colon = host;
    while (*colon && *colon != ':')
        ++colon;
    *host_size = colon - host;
    if (!*host_size || (*colon && !socket_parse_port(colon + 1, port)))
        return 0;
    return path;
}

static bool header_name_is(const char *name, const char *expected)
{
    while (*expected) {
        unsigned char c = *name++;
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if (c != (unsigned char)*expected++)
            return false;
    }
    return *name == ':';
}

static bool parse_length(const char *value, unsigned long *length)
{
    while (*value == ' ' || *value == '\t')
        ++value;
    if (*value < '0' || *value > '9')
        return false;
    unsigned long bytes = 0;
    while (*value >= '0' && *value <= '9') {
        unsigned digit = *value++ - '0';
        if (bytes > (~0ul - digit) / 10)
            return false;
        bytes = bytes * 10 + digit;
    }
    while (*value == ' ' || *value == '\t')
        ++value;
    *length = bytes;
    return !*value;
}

static const char *read_response(struct http_reader *reader, unsigned long *length)
{
    char line[HTTP_LINE_SIZE];
    if (!http_read_line(reader, line) ||
        (!http_prefix(line, "HTTP/1.0 ") && !http_prefix(line, "HTTP/1.1 ")))
        return "fetch: Invalid HTTP response.\n";
    if (http_prefix(line + 9, "404") && (!line[12] || line[12] == ' '))
        return "fetch: HTTP 404 Not Found.\n";
    if (!http_prefix(line + 9, "200") || (line[12] && line[12] != ' '))
        return "fetch: HTTP response was not 200 OK.\n";

    bool have_length = false;
    for (;;) {
        if (!http_read_line(reader, line))
            return "fetch: Incomplete HTTP headers.\n";
        if (!line[0])
            break;
        const unsigned char *colon = (const unsigned char *)line;
        while (*colon > ' ' && *colon < 127 && *colon != ':')
            ++colon;
        if (colon == (const unsigned char *)line || *colon != ':' ||
            header_name_is(line, "transfer-encoding"))
            return "fetch: Unsupported HTTP response framing.\n";
        if (header_name_is(line, "content-length")) {
            if (have_length || !parse_length(line + sizeof("content-length"), length))
                return "fetch: Invalid Content-Length.\n";
            have_length = true;
        }
    }
    return have_length ? 0 : "fetch: HTTP response has no Content-Length.\n";
}

static inline int http_get(const char *tool, const struct solin_sockaddr_in *peer, const char *host, const char *path)
{
    int fd = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
    if (fd < 0 || connect(fd, peer) < 0) {
        if (fd >= 0)
            fd_close(fd);
        write_string(2, tool);
        write_string(2, ": Could not connect.\n");
        return -1;
    }
    bool sent = write_string(fd, "GET ") && write_string(fd, path) &&
                write_string(fd, " HTTP/1.0\r\nHost: ") && write_string(fd, host) &&
                write_string(fd, "\r\nConnection: close\r\n\r\n");
    if (!sent) {
        write_string(2, tool);
        write_string(2, ": Could not send the HTTP request.\n");
        fd_close(fd);
        return -1;
    }
    return fd;
}

#endif
