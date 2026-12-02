/* This source can be built by either the host toolchain or Solin's cc. */
long console_write(const char *text, unsigned long bytes);
long file_read(const char *path, void *buffer, unsigned long bytes);
long file_write(const char *path, const void *buffer, unsigned long bytes, unsigned long flags);
void *user_alloc(unsigned long bytes);

long process_spawn(const char *path, unsigned argc, char **argv, const void *options);
long process_wait(unsigned long pid, long *status, unsigned flags);

#include "cc_link.h"
#include "cc_spawn.h"

static int general_link(int argc, char **argv, long user_mode)
{
    long pid;
    long status;
    void *options;
    status = 0;
    options = 0;
    if (user_mode) {
        options = job_options();
        if (!options) {
            link_fail("out of memory");
            return 1;
        }
    }
    pid = process_spawn("/bin/elfld", argc, argv, options);
    if (pid < 0 || process_wait(pid, &status, 0) != pid) {
        link_fail("cannot run /bin/elfld");
        return 1;
    }
    return status != 0;
}

/* Older bootstrap objects have no producer tag. Recognize their exact section
   name table as well as its index before choosing the bootstrap linker. */
static long bootstrap_object(const char *image, long size)
{
    const char *names;
    long sections;
    long at;
    long i;
    names = "\0.text\0.rodata\0.bss\0.rela.text\0.symtab\0.strtab\0.shstrtab";
    if (size < ELF_HEADER || elf_get(image + 60, 2) != OBJ_SECTIONS ||
        elf_get(image + 62, 2) != OBJ_SHSTRTAB) return 0;
    sections = link_field(image + 40);
    if (!link_range(sections, OBJ_SECTIONS * ELF_SECTION, size)) return 0;
    at = link_pos(image + sections, OBJ_SHSTRTAB);
    if (link_size(image + sections, OBJ_SHSTRTAB) != 57 || !link_range(at, 57, size)) return 0;
    i = 0;
    while (i < 57) {
        if (image[at + i] != names[i]) return 0;
        i = i + 1;
    }
    return 1;
}

int main(int argc, char **argv)
{
    char *inputs;
    long *objects;
    long used;
    long i;
    long size;
    long capacity;
    char *output;
    if (argc >= 2 && argv[1][0] == '-' && (argv[1][1] == 'k' || argv[1][1] == 'u') && !argv[1][2])
        return general_link(argc, argv, argv[1][1] == 'u');
    if (argc < 3 || argc - 2 > LINK_INPUT_LIMIT) {
        console_write("Usage: ld [-k|-u] OUTPUT INPUT.o...\n", 36);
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
        /* The bootstrap linker knows Solin cc's fixed section layout. */
        if (!bootstrap_object(inputs + used, size))
            return general_link(argc, argv, 0);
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
