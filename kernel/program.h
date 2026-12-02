#ifndef SOLIN_PROGRAM_H
#define SOLIN_PROGRAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct program {
    const uint8_t *code;
    size_t bytes;
    uintptr_t entry;
};
bool program_parse(const uint8_t *image, size_t size, struct program *program);
#endif
