#ifndef SOLIN_KERNEL_IMAGE_H
#define SOLIN_KERNEL_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct kernel_segment {
    uintptr_t address;
    size_t file_offset, file_size, memory_size;
};

struct kernel_image {
    struct kernel_segment code, data;
    uintptr_t entry;
};

bool kernel_image_parse(const uint8_t *headers, size_t header_size, size_t file_size,
                        struct kernel_image *image);

#endif
