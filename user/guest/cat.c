#include "stream.h"

static long copy(int source, long display, char *buffer)
{
    long bytes;
    char last;
    last = '\n';
    while (1) {
        bytes = fd_read(source, buffer, STREAM_BUFFER_SIZE);
        if (bytes < 0) {
            print_file_error(bytes);
            return 0;
        }
        if (!bytes)
            break;
        if (!write_all(1, buffer, bytes))
            return 0;
        last = buffer[bytes - 1];
    }
    /* Keep a terminal prompt on its own line when displaying a named file. */
    return !display || last == '\n' || write_all(1, "\n", 1);
}

int main(int argc, char **argv)
{
    char *buffer;
    long terminal;
    int status;
    int i;
    const char *path;
    long file;
    buffer = user_alloc(STREAM_BUFFER_SIZE);
    if (!buffer)
        return 1;
    if (argc == 1)
        return copy(0, 0, buffer) ? 0 : 1;

    terminal = fd_isatty(1) > 0;
    status = 0;
    i = 1;
    while (i < argc) {
        path = argv[i];
        i = i + 1;
        if (path[0] == '-' && !path[1]) {
            if (!copy(0, 0, buffer))
                status = 1;
            continue;
        }
        file = fd_open(path, SOLIN_FD_RDONLY);
        if (file < 0) {
            print_file_error(file);
            status = 1;
            continue;
        }
        if (!copy(file, terminal, buffer))
            status = 1;
        fd_close(file);
    }
    return status;
}
