#include <stddef.h>
#include <stdint.h>

/* C compilers may lower struct copies and initializers to these routines. */
void *memcpy(void *dst, const void *src, size_t count)
{
    unsigned char *out = dst;
    const unsigned char *in = src;
    /* The compositor copies rows of 32-bit pixels several times per frame.
       Keep the word loads aligned, including in the pre-MMU bootloader. */
    typedef uint64_t word64 __attribute__((may_alias));
    typedef uint32_t word32 __attribute__((may_alias));
    uintptr_t alignment = (uintptr_t)out | (uintptr_t)in;
    if ((alignment & 7) == 0) {
        while (count >= sizeof(word64)) {
            *(word64 *)out = *(const word64 *)in;
            out += sizeof(word64);
            in += sizeof(word64);
            count -= sizeof(word64);
        }
    } else if ((alignment & 3) == 0) {
        while (count >= sizeof(word32)) {
            *(word32 *)out = *(const word32 *)in;
            out += sizeof(word32);
            in += sizeof(word32);
            count -= sizeof(word32);
        }
    }
    while (count--)
        *out++ = *in++;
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

int memcmp(const void *left, const void *right, size_t count)
{
    const unsigned char *a = left, *b = right;
    while (count--)
        if (*a++ != *b++)
            return a[-1] - b[-1];
    return 0;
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
