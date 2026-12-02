/* This source can be built by either the host toolchain or Solin's cc. */
long console_write(const char *text, unsigned long bytes);
long file_read(const char *path, void *buffer, unsigned long bytes);
long file_write(const char *path, const void *buffer, unsigned long bytes, unsigned long flags);
void *user_alloc(unsigned long bytes);

#include "cc_link.h"

int main(int argc, char **argv)
{
    char *inputs;
    long *objects;
    long used;
    long i;
    long size;
    long capacity;
    char *output;
    if (argc < 3 || argc - 2 > LINK_INPUT_LIMIT) {
        console_write("Usage: ld OUTPUT INPUT.o...\n", 28);
        return 1;
    }

    inputs = user_alloc(ELF_FILE_LIMIT);
    objects = user_alloc((argc - 2) * LINK_FIELDS * 8);
    if (!inputs || !objects) {
        link_fail("out of memory");
        return 1;
    }

    used = 0;
    i = 2;
    while (i < argc) {
        size = file_read(argv[i], inputs + used, ELF_FILE_LIMIT - used);
        if (size <= 0 || size > ELF_FILE_LIMIT - used) {
            link_fail("cannot read input or combined objects exceed 512 KiB");
            return 1;
        }
        if (link_prepare(objects + (i - 2) * LINK_FIELDS, inputs + used, size) < 0)
            return 1;
        used = used + size;
        i = i + 1;
    }

    capacity = link_image(objects, argc - 2, 0, 0);
    if (capacity < 0)
        return 1;
    output = user_alloc(capacity);
    if (!output) {
        link_fail("out of memory");
        return 1;
    }

    size = link_image(objects, argc - 2, output, capacity);
    if (size < 0)
        return 1;
    if (file_write(argv[1], output, size, 1) != size) {
        link_fail("cannot write executable");
        return 1;
    }
    return 0;
}
