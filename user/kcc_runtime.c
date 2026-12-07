/* The small libc surface used by the guest kernel compiler. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include "api.h"

struct allocation {
    struct allocation *next;
    size_t size;
    bool available;
} __attribute__((aligned(16)));

static struct allocation *heap;

void free(void *ptr)
{
    if (!ptr)
        return;
    struct allocation *entry = (struct allocation *)ptr - 1;
    entry->available = true;
    for (struct allocation *block = heap; block && block->next;) {
        struct allocation *next = block->next;
        if (block->available && next->available) {
            block->size += sizeof(*next) + next->size;
            block->next = next->next;
        } else {
            block = next;
        }
    }
}

static void *allocate(size_t size)
{
    if (size > SOLIN_HEAP_SIZE - sizeof(struct allocation))
        return NULL;
    size = ((size ? size : 1) + 15) & ~(size_t)15;
    struct allocation **tail = &heap;
    while (*tail) {
        struct allocation *block = *tail;
        if (block->available && block->size >= size) {
            if (block->size >= size + sizeof(*block) + 16) {
                struct allocation *rest = (void *)((char *)(block + 1) + size);
                rest->size = block->size - size - sizeof(*rest);
                rest->available = true;
                rest->next = block->next;
                block->next = rest;
                block->size = size;
            }
            block->available = false;
            return block + 1;
        }
        tail = &block->next;
    }
    struct allocation *block = user_alloc(sizeof(*block) + size);
    if (!block)
        return NULL;
    block->size = size;
    block->available = false;
    block->next = NULL;
    *tail = block;
    return block + 1;
}

void *realloc(void *ptr, size_t size)
{
    if (!size) {
        free(ptr);
        return NULL;
    }
    if (!ptr)
        return allocate(size);
    struct allocation *block = (struct allocation *)ptr - 1;
    if (size <= block->size)
        return ptr;
    void *next = allocate(size);
    if (next) {
        memcpy(next, ptr, block->size);
        free(ptr);
    }
    return next;
}

int memcmp(const void *left, const void *right, size_t count)
{
    const unsigned char *a = left, *b = right;
    while (count--)
        if (*a++ != *b++)
            return a[-1] - b[-1];
    return 0;
}

int strncmp(const char *a, const char *b, size_t count)
{
    while (count && *a && *a == *b) {
        ++a;
        ++b;
        --count;
    }
    return count ? (unsigned char)*a - (unsigned char)*b : 0;
}

char *strcpy(char *dst, const char *src)
{
    return memcpy(dst, src, strlen(src) + 1);
}

char *strchr(const char *text, int ch)
{
    while ((unsigned char)*text != (unsigned char)ch && *text)
        ++text;
    return (unsigned char)*text == (unsigned char)ch ? (char *)text : NULL;
}

char *strrchr(const char *text, int ch)
{
    for (const char *end = text + strlen(text); ; --end) {
        if ((unsigned char)*end == (unsigned char)ch)
            return (char *)end;
        if (end == text)
            return NULL;
    }
}

char *strstr(const char *text, const char *part)
{
    if (!*part)
        return (char *)text;
    size_t size = strlen(part);
    for (; *text; ++text)
        if (!strncmp(text, part, size))
            return (char *)text;
    return NULL;
}

void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *))
{
    unsigned char *bytes = base;
    for (size_t gap = count / 2; gap; gap /= 2)
        for (size_t i = gap; i < count; ++i)
            for (size_t j = i; j >= gap; j -= gap) {
                unsigned char *a = bytes + (j - gap) * size, *b = bytes + j * size;
                if (compare(a, b) <= 0)
                    break;
                for (size_t k = 0; k < size; ++k) {
                    unsigned char value = a[k];
                    a[k] = b[k];
                    b[k] = value;
                }
            }
}

int *__errno_location(void)
{
    static int error;
    return &error;
}

/* musl's internal numeric-conversion routines use this hidden spelling. */
extern __typeof__(__errno_location) ___errno_location __attribute__((alias("__errno_location"), copy(__errno_location)));

int open(const char *path, int flags, ...)
{
    if (flags != O_RDONLY) {
        errno = EINVAL;
        return -1;
    }
    long fd = fd_open(path, SOLIN_FD_RDONLY);
    if (fd < 0)
        errno = fd == SOLIN_FD_TABLE_FULL ? EMFILE : ENOENT;
    return fd < 0 ? -1 : (int)fd;
}

ssize_t read(int fd, void *data, size_t size)
{
    long count = fd_read(fd, data, size);
    if (count < 0)
        errno = EIO;
    return count < 0 ? -1 : count;
}

int close(int fd)
{
    if (fd_close(fd) >= 0)
        return 0;
    errno = EBADF;
    return -1;
}

char *solin_tcc_getcwd(char *buf, size_t capacity)
{
    return getcwd(buf, capacity) > 0 ? buf : NULL;
}

/* Resolve the dot components used by #pragma once. Solin has no symlinks. */
char *realpath(const char *path, char *out)
{
    enum { CAPACITY = 1024 };
    char absolute[CAPACITY];
    size_t length = 1;
    absolute[0] = '/';
    if (*path != '/') {
        if (!solin_tcc_getcwd(absolute, sizeof(absolute)))
            return NULL;
        length = strlen(absolute);
    }
    while (*path) {
        if (*path == '/') {
            ++path;
            continue;
        }
        const char *start = path;
        while (*path && *path != '/')
            ++path;
        size_t size = path - start;
        if (size == 1 && start[0] == '.')
            continue;
        if (size == 2 && start[0] == '.' && start[1] == '.') {
            while (length > 1 && absolute[--length] != '/') {}
            continue;
        }
        if (size + length + 1 >= sizeof(absolute))
            return NULL;
        if (length > 1)
            absolute[length++] = '/';
        memcpy(absolute + length, start, size);
        length += size;
    }
    absolute[length] = 0;
    if (!out)
        out = allocate(length + 1);
    return out ? memcpy(out, absolute, length + 1) : NULL;
}

/* TinyCC uses these streams only through the functions below. */
static FILE output_stream, error_stream, object_stream;
FILE *stdout = &output_stream;
FILE *stderr = &error_stream;
static char *object;
static size_t object_size, object_capacity;
static bool write_failed;

FILE *solin_object_begin(size_t bytes)
{
    object = allocate(bytes);
    object_capacity = bytes;
    return object ? &object_stream : NULL;
}

int solin_object_finish(const char *path, int status)
{
    if (status)
        return -1;
    if (write_failed || object_size != object_capacity) {
        fputs("cc: cannot assemble object\n", stderr);
        return -1;
    }
    long written = file_write(path, object, object_size, 0);
    if (written == (long)object_size)
        return 0;
    fprintf(stderr, "cc: cannot write object '%s': %s", path, file_error_text(written));
    return -1;
}

size_t fwrite(const void *data, size_t size, size_t count, FILE *stream)
{
    if (!size || !count)
        return 0;
    if (count > SIZE_MAX / size)
        return 0;
    size_t bytes = size * count;
    if (stream == &object_stream) {
        if (write_failed || bytes > object_capacity - object_size) {
            write_failed = true;
            return 0;
        }
        memcpy(object + object_size, data, bytes);
        object_size += bytes;
        return count;
    }
    size_t total = 0;
    while (total < bytes) {
        long n = fd_write(stream == stderr ? 2 : 1, (const char *)data + total, bytes - total);
        if (n <= 0)
            break;
        total += n;
    }
    return total / size;
}

int fputc(int ch, FILE *stream)
{
    unsigned char byte = ch;
    return fwrite(&byte, 1, 1, stream) ? byte : EOF;
}

int fputs(const char *text, FILE *stream)
{
    size_t size = strlen(text);
    return fwrite(text, 1, size, stream) == size ? 0 : EOF;
}

int fflush(FILE *stream)
{
    (void)stream;
    return 0;
}

struct format_output {
    char *buf;
    size_t limit, used;
};

static void format_byte(struct format_output *out, char byte)
{
    if (out->used < out->limit)
        out->buf[out->used] = byte;
    ++out->used;
}

static int width_value(const char **fmt)
{
    int value = 0;
    while (**fmt >= '0' && **fmt <= '9')
        value = value * 10 + *(*fmt)++ - '0';
    return value;
}

int vsnprintf(char *buffer, size_t capacity, const char *fmt, va_list args)
{
    struct format_output out = {buffer, capacity ? capacity - 1 : 0, 0};
    while (*fmt) {
        char c = *fmt++;
        if (c != '%') {
            format_byte(&out, c);
            continue;
        }
        bool left = false, zero = false, alternate = false;
        while (*fmt == '-' || *fmt == '0' || *fmt == '#') {
            left |= *fmt == '-';
            zero |= *fmt == '0';
            alternate |= *fmt++ == '#';
        }
        int width = *fmt == '*' ? (++fmt, va_arg(args, int)) : width_value(&fmt);
        if (width < 0) {
            width = -width;
            left = true;
        }
        int precision = -1;
        if (*fmt == '.') {
            ++fmt;
            precision = *fmt == '*' ? (++fmt, va_arg(args, int)) : width_value(&fmt);
        }
        int longs = 0;
        if (*fmt == 'z' || *fmt == 't') {
            ++fmt;
            longs = 1;
        } else {
            while (*fmt == 'l') {
                ++fmt;
                ++longs;
            }
        }
        if (!*fmt)
            break;
        c = *fmt++;
        char digits[24], one = c;
        const char *text = &one, *prefix = "";
        int size = 1, leading = 0;
        if (c == 's') {
            text = va_arg(args, const char *);
            if (!text)
                text = "(null)";
            size = 0;
            while ((precision < 0 || size < precision) && text[size])
                ++size;
        } else if (c == 'c') {
            one = (char)va_arg(args, int);
        } else if (c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X' || c == 'o' || c == 'p') {
            uint64_t value;
            if (c == 'd' || c == 'i') {
                int64_t n = longs > 1 ? va_arg(args, long long) :
                            longs ? va_arg(args, long) : va_arg(args, int);
                prefix = n < 0 ? "-" : "";
                value = n < 0 ? 0 - (uint64_t)n : (uint64_t)n;
            } else if (c == 'p') {
                value = (uintptr_t)va_arg(args, void *);
                prefix = "0x";
            } else {
                value = longs > 1 ? va_arg(args, unsigned long long) :
                        longs ? va_arg(args, unsigned long) : va_arg(args, unsigned);
                if (alternate && value)
                    prefix = c == 'x' ? "0x" : c == 'X' ? "0X" : c == 'o' ? "0" : "";
            }
            unsigned base = c == 'x' || c == 'X' || c == 'p' ? 16 : c == 'o' ? 8 : 10;
            const char *alphabet = c == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            char *end = digits + sizeof(digits), *start = end;
            if (value || precision != 0) {
                do {
                    *--start = alphabet[value % base];
                    value /= base;
                } while (value);
            }
            text = start;
            size = end - start;
            leading = precision > size ? precision - size : 0;
        }
        int pad = width - size - leading - (int)strlen(prefix);
        if (!left && !(zero && precision < 0))
            for (int i = 0; i < pad; ++i)
                format_byte(&out, ' ');
        while (*prefix)
            format_byte(&out, *prefix++);
        if (!left && zero && precision < 0)
            leading += pad > 0 ? pad : 0;
        for (int i = 0; i < leading; ++i)
            format_byte(&out, '0');
        for (int i = 0; i < size; ++i)
            format_byte(&out, text[i]);
        if (left)
            for (int i = 0; i < pad; ++i)
                format_byte(&out, ' ');
    }
    if (capacity)
        buffer[out.used < out.limit ? out.used : out.limit] = 0;
    return out.used <= INT_MAX ? (int)out.used : -1;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int result = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return result;
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int result = vsnprintf(buf, SIZE_MAX, fmt, args);
    va_end(args);
    return result;
}

int vfprintf(FILE *stream, const char *fmt, va_list args)
{
    char buf[2048];
    int size = vsnprintf(buf, sizeof(buf), fmt, args);
    size_t available = size < 0 ? 0 : (size_t)size < sizeof(buf) ? (size_t)size : sizeof(buf) - 1;
    return fwrite(buf, 1, available, stream) == available ? size : -1;
}

int fprintf(FILE *stream, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int result = vfprintf(stream, fmt, args);
    va_end(args);
    return result;
}

int printf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int result = vfprintf(stdout, fmt, args);
    va_end(args);
    return result;
}
