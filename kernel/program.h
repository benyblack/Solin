#ifndef SOLIN_PROGRAM_H
#define SOLIN_PROGRAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct program_segment {
    const uint8_t *data;
    size_t file_size, memory_size;
};

struct program {
    struct program_segment text, data;
    uintptr_t entry;
    bool legacy_stack;
};
bool program_parse(const uint8_t *image, size_t size, struct program *program);
#endif
