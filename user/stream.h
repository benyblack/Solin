#ifndef SOLIN_STREAM_H
#define SOLIN_STREAM_H

#include "api.h"
#include <stdbool.h>

static inline bool write_all(int fd, const void *buffer, unsigned long bytes)
{
    const char *cursor = buffer;
    while (bytes) {
        long written = fd_write(fd, cursor, bytes);
        if (written <= 0)
            return false;
        cursor += written;
        bytes -= written;
    }
    return true;
}

static inline bool write_string(int fd, const char *text)
{
    const char *end = text;
    while (*end)
        ++end;
    return write_all(fd, text, end - text);
}

static inline char *format_unsigned(char *end, unsigned long value)
{
    do {
        *--end = '0' + value % 10;
        value /= 10;
    } while (value);
    return end;
}

#endif
