#ifndef SOLIN_RNG_H
#define SOLIN_RNG_H

#include <stdbool.h>
#include <stddef.h>

enum { RNG_READ_MAX = 256 };

bool rng_init(void);
/* Returns available bytes up to RNG_READ_MAX, SOLIN_NET_AGAIN if pending on
   a nonblocking read, or SOLIN_FILE_IO if the device is unavailable. */
long rng_read(void *out, size_t count, bool nonblocking);

#endif
