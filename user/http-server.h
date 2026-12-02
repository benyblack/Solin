#ifndef SOLIN_HTTP_SERVER_H
#define SOLIN_HTTP_SERVER_H

#include "http-tools.h"
#include "socket-tools.h"

static bool reply(int fd, const char *status, unsigned length)
{
    char digits[10];
    char *end = digits + sizeof(digits);
    char *number = format_unsigned(end, length);
    return write_string(fd, "HTTP/1.0 ") && write_string(fd, status) &&
           write_string(fd, "\r\nContent-Type: application/octet-stream\r\nContent-Length: ") &&
           write_all(fd, number, end - number) &&
           write_string(fd, "\r\nConnection: close\r\n\r\n");
}

static int hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Resolve only relative names beneath the directory pinned as our cwd. */
static bool request_path(const char *url, char path[SOLIN_PATH_MAX])
{
    if (*url++ != '/')
        return false;
    unsigned length = 0, component = 0;
    for (;;) {
        unsigned char c = *url;
        if (!c || c == '?' || c == '/') {
            if (!component || (path[length - component] == '.' &&
                (component == 1 || (component == 2 && path[length - 1] == '.'))))
                return false;
            if (c != '/')
                break;
            if (length == SOLIN_PATH_MAX - 1)
                return false;
            path[length++] = '/';
            component = 0;
            ++url;
            continue;
        }
        ++url;
        if (c == '%') {
            int high = hex_digit(*url);
            if (high < 0)
                return false;
            int low = hex_digit(url[1]);
            if (low < 0)
                return false;
            url += 2;
            c = high * 16 + low;
        } else if (c == '#') {
            return false;
        }
        if (c < ' ' || c == 127 || c == '/' || c == '\\' ||
            length == SOLIN_PATH_MAX - 1 || component == SOLIN_NAME_MAX - 1)
            return false;
        path[length++] = c;
        ++component;
    }
    path[length] = '\0';
    return true;
}

typedef bool (*http_route)(int fd, const char *path);

static void http_serve(int fd, http_route route)
{
    struct http_reader request;
    http_reader_init(&request, fd);
    char line[HTTP_LINE_SIZE], path[SOLIN_PATH_MAX];
    if (!http_read_line(&request, line))
        return;
    if (!http_prefix(line, "GET ")) {
        reply(fd, "405 Method Not Allowed", 0);
        return;
    }
    char *end = line + 4;
    while (*end && *end != ' ')
        ++end;
    if (!*end || (!http_equal(end + 1, "HTTP/1.0") && !http_equal(end + 1, "HTTP/1.1"))) {
        reply(fd, "400 Bad Request", 0);
        return;
    }
    *end = '\0';
    bool valid_path = request_path(line + 4, path);
    do {
        if (!http_read_line(&request, line)) {
            reply(fd, "400 Bad Request", 0);
            return;
        }
    } while (*line);

    if (valid_path && route && route(fd, path))
        return;

    struct solin_file_info info;
    if (!valid_path || file_stat(path, &info, SOLIN_FILE_SELF) != 1 ||
        info.kind == SOLIN_FILE_DIRECTORY) {
        reply(fd, "404 Not Found", 0);
        return;
    }
    int file = fd_open(path, SOLIN_FD_RDONLY);
    if (file < 0) {
        reply(fd, "404 Not Found", 0);
        return;
    }
    /* Archive publication can replace the pathname between stat and open.
       Frame the response using the file this request actually holds. */
    long size = fd_size(file);
    unsigned length = size >= 0 ? (unsigned)size : info.size;
    if (reply(fd, "200 OK", length)) {
        unsigned left = length;
        while (left) {
            unsigned size = left < sizeof(request.buffer) ? left : sizeof(request.buffer);
            long count = fd_read(file, request.buffer, size);
            if (count <= 0 || !write_all(fd, request.buffer, count))
                break;
            left -= count;
        }
    }
    fd_close(file);
}

static int http_server(int argc, char **argv, http_route route)
{
    struct solin_sockaddr_in local = {SOLIN_AF_INET, 0, SOLIN_INADDR_ANY};
    if (argc != 3 || !socket_parse_port(argv[1], &local.port)) {
        write_string(2, "Usage: httpd PORT DIRECTORY\n");
        return 1;
    }
    long error = chdir(argv[2]);
    if (error < 0) {
        print_file_error(error);
        return 1;
    }
    int server = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
    if (server < 0 || bind(server, &local) < 0 || listen(server, 4) < 0) {
        write_string(2, "httpd could not listen on the port.\n");
        return 1;
    }
    print("HTTP server ready.\n");
    for (;;) {
        int client = accept(server, 0);
        if (client < 0) {
            write_string(2, "httpd could not accept a connection.\n");
            return 1;
        }
        http_serve(client, route);
        fd_close(client);
    }
}

#endif
