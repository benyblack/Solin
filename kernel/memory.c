#include <stddef.h>

/* GCC may lower struct copies and initializers to these freestanding routines. */
void *memcpy(void *dst, const void *src, size_t count)
{
    unsigned char *out = dst;
    const unsigned char *in = src;
    for (size_t i = 0; i < count; ++i)
        out[i] = in[i];
    return dst;
}

void *memset(void *dst, int byte, size_t count)
{
    unsigned char *out = dst;
    for (size_t i = 0; i < count; ++i)
        out[i] = (unsigned char)byte;
    return dst;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

size_t strlen(const char *text)
{
    const char *end = text;
    while (*end)
        ++end;
    return end - text;
}
