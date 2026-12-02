#include "stream.h"

long write_all(int fd, const char *buffer, long bytes)
{
    long written;
    while (bytes) {
        written = fd_write(fd, buffer, bytes);
        if (written <= 0)
            return 0;
        buffer = buffer + written;
        bytes = bytes - written;
    }
    return 1;
}

static const char *file_error(long error)
{
    if (error == -2)
        return "File not found.\n";
    if (error == -3)
        return "Directory not found.\n";
    if (error == -4)
        return "Not a directory.\n";
    if (error == -5)
        return "Is a directory.\n";
    if (error == -6)
        return "Path component exceeds 31 characters.\n";
    if (error == -7)
        return "File or directory entry exceeds the buffer size.\n";
    if (error == -8)
        return "I/O failed. Check the disk.\n";
    if (error == -9)
        return "Storage is full.\n";
    if (error == -10)
        return "Unsupported Solin executable.\n";
    if (error == -11)
        return "File exists.\n";
    if (error == -12)
        return "Directory is not empty.\n";
    if (error == -13)
        return "Directory is in use.\n";
    if (error == -14)
        return "Use the directory's own name to remove it.\n";
    if (error == -30)
        return "Bad file descriptor.\n";
    if (error == -31)
        return "Too many open files.\n";
    if (error == -32)
        return "Broken pipe.\n";
    return "Invalid path or buffer.\n";
}

void print_file_error(long error)
{
    const char *message;
    long length;
    message = file_error(error);
    length = 0;
    while (message[length])
        length = length + 1;
    fd_write(2, message, length);
}
