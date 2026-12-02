#ifndef SOLIN_BLOCK_H
#define SOLIN_BLOCK_H

#include <stdbool.h>
#include <stdint.h>

bool block_init(unsigned sectors_needed);
/* Buffers remain resident for the lifetime of the guest. */
bool block_transfer(bool write, unsigned sector, void *buffer, unsigned bytes);
bool block_sync(void);
#endif
