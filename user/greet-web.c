#include "http-server.h"

#define STATE_DIR "/var/lib/greet-web"
#define VISITS STATE_DIR "/visits"

static const char greeting[] = "Hello from Solin";
static const char visit_prefix[] = "Hello from Solin #";

static bool ensure_directory(const char *path)
{
    struct solin_file_info info;
    long result = file_stat(path, &info, SOLIN_FILE_SELF);
    if (result == 1)
        return info.kind == SOLIN_FILE_DIRECTORY;
    if (result != SOLIN_FILE_MISSING)
        return false;
    result = file_mkdir(path);
    return result == 0 || (result == SOLIN_FILE_EXISTS &&
           file_stat(path, &info, SOLIN_FILE_SELF) == 1 && info.kind == SOLIN_FILE_DIRECTORY);
}

static void visit(int client)
{
    char digits[20];
    long count = file_read(VISITS, digits, sizeof(digits));
    if (count == SOLIN_FILE_PARENT_MISSING && ensure_directory("/var") &&
        ensure_directory("/var/lib") && ensure_directory(STATE_DIR))
        count = file_read(VISITS, digits, sizeof(digits));

    unsigned long previous = 0;
    if (count != SOLIN_FILE_MISSING) {
        if (count <= 0)
            goto unavailable;
        for (long i = 0; i < count; ++i) {
            unsigned digit = (unsigned char)digits[i] - '0';
            if (digit > 9 || previous > (~0UL - digit) / 10)
                goto unavailable;
            previous = previous * 10 + digit;
        }
        if (previous == ~0UL)
            goto unavailable;
    }

    char *end = digits + sizeof(digits);
    char *start = format_unsigned(end, previous + 1);
    unsigned length = end - start;
    /* A whole-file write stages the replacement and publishes one checkpoint.
       The server handles visits serially and acknowledges them after publication. */
    if (file_write(VISITS, start, length, 0) != (long)length)
        goto unavailable;
    if (reply(client, "200 OK", sizeof(visit_prefix) - 1 + length) &&
        write_string(client, visit_prefix))
        write_all(client, start, length);
    return;

unavailable:
    reply(client, "500 Internal Server Error", 0);
}

static bool greet_route(int client, const char *path)
{
    if (http_equal(path, "health")) {
        if (reply(client, "200 OK", sizeof(greeting) - 1))
            write_string(client, greeting);
        return true;
    }
    if (http_equal(path, "visit")) {
        visit(client);
        return true;
    }
    return false;
}

int main(int argc, char **argv)
{
    return http_server(argc, argv, greet_route);
}
