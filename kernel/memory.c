#include <stddef.h>
#include <stdint.h>

/* C compilers may lower struct copies and initializers to these routines. */
void *memcpy(void *dst, const void *src, size_t count)
{
    unsigned char *out = dst;
    const unsigned char *in = src;
    for (size_t i = 0; i < count; ++i)
        out[i] = in[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t count)
{
    unsigned char *out = dst;
    const unsigned char *in = src;
    if ((uintptr_t)out <= (uintptr_t)in || (uintptr_t)out - (uintptr_t)in >= count) {
        for (size_t i = 0; i < count; ++i)
            out[i] = in[i];
    } else {
        while (count) {
            --count;
            out[count] = in[count];
        }
    }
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
