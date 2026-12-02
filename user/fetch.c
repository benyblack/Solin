#include "dns.h"
#include "http-client.h"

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
    char host[DNS_MAX_HOST_TEXT + sizeof(":65535")];
    unsigned host_size;
    struct solin_sockaddr_in peer = {SOLIN_AF_INET, 80, 0};
    const char *path = argc == 3 ? parse_url(argv[1], host, sizeof(host), &host_size, &peer.port) : 0;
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

    int fd = http_get("fetch", &peer, host, path);
    if (fd < 0)
        return 1;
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
