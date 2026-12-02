#include "stream.h"

static bool copy(int source, bool display)
{
    char buffer[4096];
    char last = '\n';
    for (;;) {
        long bytes = fd_read(source, buffer, sizeof(buffer));
        if (bytes < 0) {
            print_file_error(bytes);
            return false;
        }
        if (!bytes)
            break;
        if (!write_all(1, buffer, bytes))
            return false;
        last = buffer[bytes - 1];
    }
    /* Keep a terminal prompt on its own line when displaying a named file. */
    return !display || last == '\n' || write_all(1, "\n", 1);
}

int main(int argc, char **argv)
{
    if (argc == 1)
        return copy(0, false) ? 0 : 1;

    bool terminal = fd_isatty(1) > 0;
    int status = 0;
    for (int i = 1; i < argc; ++i) {
        const char *path = argv[i];
        if (path[0] == '-' && !path[1]) {
            if (!copy(0, false))
                status = 1;
            continue;
        }
        long file = fd_open(path, SOLIN_FD_RDONLY);
        if (file < 0) {
            print_file_error(file);
            status = 1;
            continue;
        }
        if (!copy(file, terminal))
            status = 1;
        fd_close(file);
    }
    return status;
}
