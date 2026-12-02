#include "dns.h"
#include "http-tools.h"
#include "socket-tools.h"

enum { FETCH_AUTHORITY_SIZE = DNS_MAX_HOST_TEXT + sizeof(":65535") };

static const char *parse_url(const char *url, char host[FETCH_AUTHORITY_SIZE], unsigned *host_size,
                             uint16_t *port)
{
    if (!http_prefix(url, "http://"))
        return 0;
    url += sizeof("http://") - 1;
    unsigned size = 0;
    while (url[size] && url[size] != '/') {
        if (size == FETCH_AUTHORITY_SIZE - 1)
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

static const char *output_name(const char *path)
{
    const char *name = path;
    unsigned length = 0;
    while (path[length]) {
        if (length == SOLIN_PATH_MAX - 1)
            return 0;
        if (path[length] == '/')
            name = path + length + 1;
        ++length;
    }
    if (!*name || http_equal(name, ".") || http_equal(name, "..") ||
        path + length - name >= SOLIN_NAME_MAX)
        return 0;
    if (name != path) {
        char parent[SOLIN_PATH_MAX];
        unsigned size = name - path;
        for (unsigned i = 0; i < size; ++i)
            parent[i] = path[i];
        parent[size] = '\0';
        if (chdir(parent) < 0)
            return 0;
    }
    return name;
}

static bool save_response(struct http_reader *reader, unsigned long length, const char *output)
{
    static const char digits[] = "0123456789abcdef";
    char stage[] = ".fetch-00/body";
    char *tag = stage + sizeof(".fetch-") - 1;
    char *slash = stage + sizeof(".fetch-00") - 1;

    /* A directory creation reserves a unique name atomically for concurrent fetches. */
    *slash = '\0';
    long result = SOLIN_FILE_EXISTS;
    for (unsigned index = 0; index < 256 && result == SOLIN_FILE_EXISTS; ++index) {
        tag[0] = digits[index / 16];
        tag[1] = digits[index % 16];
        if (!http_equal(stage, output))
            result = file_mkdir(stage);
    }
    if (result < 0) {
        print_file_error(result);
        return false;
    }
    *slash = '/';

    int file = fd_open(stage, SOLIN_FD_WRONLY | SOLIN_FD_CREAT);
    if (file < 0) {
        print_file_error(file);
    } else {
        while (length) {
            if (reader->position == reader->length && !http_fill(reader)) {
                write_string(2, "fetch: HTTP response body was interrupted.\n");
                break;
            }
            unsigned available = reader->length - reader->position;
            unsigned count = length < available ? length : available;
            if (!write_all(file, reader->buffer + reader->position, count)) {
                write_string(2, "fetch: Could not write the response body.\n");
                break;
            }
            reader->position += count;
            length -= count;
        }
    }
    result = file < 0 ? file : fd_close(file);
    bool complete = file >= 0 && !length && result == 0;
    if (complete) {
        result = file_rename(stage, output);
        if (result < 0)
            print_file_error(result);
        complete = result == 0;
    }
    if (file >= 0 && !complete)
        file_remove(stage);
    *slash = '\0';
    file_remove(stage);
    return complete;
}

int main(int argc, char **argv)
{
    unsigned long limit = ~0ul;
    if (argc == 5 && http_equal(argv[1], "--max-size") &&
        parse_length(argv[2], &limit)) {
        argv += 2;
        argc -= 2;
    }
    char host[FETCH_AUTHORITY_SIZE];
    unsigned host_size;
    struct solin_sockaddr_in peer = {SOLIN_AF_INET, 80, 0};
    const char *path = argc == 3 ? parse_url(argv[1], host, &host_size, &peer.port) : 0;
    if (!path) {
        write_string(2, "Usage: fetch [--max-size BYTES] http://HOST[:PORT]/path OUTPUT\n");
        return 1;
    }
    char separator = host[host_size];
    host[host_size] = '\0';
    enum dns_result resolved = dns_resolve_ipv4(host, &peer.address);
    host[host_size] = separator;
    if (resolved != DNS_OK) {
        dns_print_error("fetch", resolved);
        return 1;
    }
    if (!peer.address) {
        write_string(2, "Usage: fetch [--max-size BYTES] http://HOST[:PORT]/path OUTPUT\n");
        return 1;
    }
    const char *output = output_name(argv[2]);
    if (!output) {
        write_string(2, "fetch: Invalid output path.\n");
        return 1;
    }

    int fd = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
    if (fd < 0 || connect(fd, &peer) < 0) {
        write_string(2, "fetch: Could not connect.\n");
        return 1;
    }
    bool sent = write_string(fd, "GET ") && write_string(fd, path) &&
                write_string(fd, " HTTP/1.0\r\nHost: ") && write_string(fd, host) &&
                write_string(fd, "\r\nConnection: close\r\n\r\n");
    if (!sent) {
        write_string(2, "fetch: Could not send the HTTP request.\n");
        return 1;
    }
    struct http_reader response;
    http_reader_init(&response, fd);
    unsigned long length = 0;
    const char *error = read_response(&response, &length);
    if (!error && length > limit)
        error = "fetch: HTTP response exceeds the size limit.\n";
    bool saved = !error && save_response(&response, length, output);
    if (error)
        write_string(2, error);
    fd_close(fd);
    return saved ? 0 : 1;
}
