#include "http-client.h"
#include "ipv4_text.h"

/* A trial checks the candidate on this guest. Require an exact body in a
   complete HTTP 200 response, within one deadline covering all network I/O. */
static bool parse_pid(const char *text, unsigned long *pid)
{
    unsigned long value = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9' || value > (~0ul - (*text - '0')) / 10)
            return false;
        value = value * 10 + (*text - '0');
    }
    *pid = value;
    return value != 0;
}

int main(int argc, char **argv)
{
    char host[sizeof("255.255.255.255:65535")];
    unsigned host_size;
    struct solin_sockaddr_in peer = {SOLIN_AF_INET, 80, 0};
    const char *path = (argc == 3 || argc == 4) ? parse_url(argv[1], host, sizeof(host), &host_size, &peer.port) : 0;
    unsigned long pid = 0;
    if (!path || (argc == 4 && !parse_pid(argv[3], &pid))) {
        write_string(2, "Usage: health http://LOCAL-IP[:PORT]/path EXPECTED [SERVICE_PID]\n");
        return 1;
    }
    if (process_alarm(3000) < 0)
        return 1;
    char separator = host[host_size];
    host[host_size] = 0;
    struct solin_ipv4_config config;
    bool local = parse_ipv4(host, &peer.address) && peer.address &&
                 solin_ipv4_status(&config) == 0 && config.configured && peer.address == config.address;
    host[host_size] = separator;
    if (!local) {
        write_string(2, "health: Use this guest's configured IPv4 address.\n");
        return 1;
    }
    if (pid && process_service_listens(pid, peer.port, 1) != 1) {
        write_string(2, "health: Service does not own the listener.\n");
        return 1;
    }
    int fd = http_get("health", &peer, host, path);
    if (fd < 0)
        return 1;
    struct http_reader response;
    http_reader_init(&response, fd);
    unsigned long length = 0;
    bool match = !read_response(&response, &length);
    const char *expected = argv[2];
    unsigned long size = 0;
    while (expected[size])
        ++size;
    match = match && length == size;
    for (unsigned long i = 0; match && i < size; ++i) {
        if (response.position == response.length && !http_fill(&response))
            match = false;
        else
            match = response.buffer[response.position++] == expected[i];
    }
    fd_close(fd);
    if (pid && process_service_listens(pid, peer.port, 0) != 1)
        match = false;
    if (!match)
        write_string(2, "health: HTTP status or response body did not match.\n");
    return !match;
}
