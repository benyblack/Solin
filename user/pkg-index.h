#ifndef SOLIN_PKG_INDEX_H
#define SOLIN_PKG_INDEX_H

#include <stdbool.h>
#include <stdint.h>

#define PKG_INDEX_HEADER "SOLIN-PKG-INDEX 1\n"
#define PKG_INDEX_LIMIT 16384
#define PKG_SIGNED_HEADER "SOLIN-PKG-SIGNED 1\n"

/* Prefix and generation, hex Ed25519 signature line, and index body. */
enum { PKG_SIGNED_LIMIT = sizeof(PKG_SIGNED_HEADER) - 1 + 20 + 1 + 129 + PKG_INDEX_LIMIT };

static inline bool pkg_index_generation(const char *text, unsigned long length, uint64_t *value)
{
    if (!length || text[0] < '1' || text[0] > '9')
        return false;
    *value = 0;
    for (unsigned long i = 0; i < length; ++i) {
        unsigned digit = (unsigned)(text[i] - '0');
        if (digit > 9 || *value > (UINT64_MAX - digit) / 10)
            return false;
        *value = *value * 10 + digit;
    }
    return true;
}
#endif
