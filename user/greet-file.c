#include "stream.h"

int main(void)
{
    int fd = fd_open("/share/greet/message.txt", SOLIN_FD_RDONLY);
    if (fd < 0) {
        print_file_error(fd);
        return 1;
    }
    char buffer[256];
    long count;
    while ((count = fd_read(fd, buffer, sizeof(buffer))) > 0) {
        if (!write_all(1, buffer, count))
            return 1;
    }
    fd_close(fd);
    if (count < 0)
        print_file_error(count);
    return count < 0;
}
