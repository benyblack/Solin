#include "stream.h"

static bool equal(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static unsigned parse_count(const char *text)
{
    unsigned count = 0;
    while (*text >= '0' && *text <= '9') {
        count = count * 10 + (*text++ - '0');
        if (count > 256)
            return 0;
    }
    return *text ? 0 : count;
}

static int report_error(long error)
{
    if (error == SOLIN_NET_NO_DEVICE)
        write_string(2, "ether: no Ethernet device.\n");
    else if (error == SOLIN_NET_TIMED_OUT)
        write_string(2, "ether: Ethernet transmit timed out.\n");
    else
        write_string(2, "ether: Ethernet I/O failed.\n");
    return 1;
}

static int send_hello(unsigned count)
{
    long deadline = system_uptime() + 5;
    while (count) {
        long sent = ether_hello_send();
        if (sent == SOLIN_NET_AGAIN) {
            if (system_uptime() >= deadline)
                return report_error(SOLIN_NET_TIMED_OUT);
        } else if (sent < 0) {
            return report_error(sent);
        } else {
            --count;
        }
    }
    write_string(1, "sent " SOLIN_ETHER_HELLO "\n");
    return 0;
}

static int receive_hello(unsigned count)
{
    long deadline = system_uptime() + 5;
    char message[SOLIN_ETHER_HELLO_SIZE];
    while (count) {
        long bytes = ether_hello_receive(message, sizeof(message));
        if (bytes < 0)
            return report_error(bytes);
        if (bytes) {
            if (!write_all(1, message, bytes) || !write_string(1, "\n"))
                return 1;
            --count;
        } else if (system_uptime() >= deadline) {
            write_string(2, "ether: receive timed out.\n");
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 || argc == 3) {
        unsigned count = argc == 3 ? parse_count(argv[2]) : 1;
        if (count && equal(argv[1], "send"))
            return send_hello(count);
        if (count && equal(argv[1], "receive"))
            return receive_hello(count);
    }
    write_string(2, "Usage: ether send|receive [COUNT]\n");
    return 1;
}
