#ifndef SOLIN_HTTP_TOOLS_H
#define SOLIN_HTTP_TOOLS_H

#include "stream.h"

enum { HTTP_BUFFER_SIZE = 4096, HTTP_LINE_SIZE = 1024, HTTP_HEAD_SIZE = 8192 };

struct http_reader {
    int fd;
    unsigned position, length, head_left;
    char buffer[HTTP_BUFFER_SIZE];
};

static inline void http_reader_init(struct http_reader *reader, int fd)
{
    reader->fd = fd;
    reader->position = 0;
    reader->length = 0;
    reader->head_left = HTTP_HEAD_SIZE;
}

static inline bool http_prefix(const char *text, const char *prefix)
{
    while (*prefix)
        if (*text++ != *prefix++)
            return false;
    return true;
}

static inline bool http_equal(const char *text, const char *expected)
{
    while (*text && *text == *expected) {
        ++text;
        ++expected;
    }
    return *text == *expected;
}

static inline bool http_fill(struct http_reader *reader)
{
    long count = fd_read(reader->fd, reader->buffer, sizeof(reader->buffer));
    if (count <= 0)
        return false;
    reader->position = 0;
    reader->length = count;
    return true;
}

/* Bound the total header size as well as each line. Keep any unread body bytes. */
static inline bool http_read_line(struct http_reader *reader, char line[HTTP_LINE_SIZE])
{
    unsigned size = 0;
    bool cr = false;
    while (reader->head_left) {
        if (reader->position == reader->length && !http_fill(reader))
            return false;
        unsigned char c = reader->buffer[reader->position++];
        --reader->head_left;
        if (cr) {
            line[size] = '\0';
            return c == '\n';
        }
        if (c == '\r') {
            cr = true;
        } else {
            if ((c < ' ' && c != '\t') || c == 127 || size == HTTP_LINE_SIZE - 1)
                return false;
            line[size++] = c;
        }
    }
    return false;
}

#endif
