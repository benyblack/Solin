/* Offline installer. Use the same on-disk structures and ELF checks as the guest. */
#include "block.h"
#include "program.h"
#include "store.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static FILE *disk;
static long disk_bytes;
static uint8_t image[PROGRAM_MAX];

bool block_init(unsigned sectors)
{
    return disk_bytes >= (long)sectors * 512;
}

bool block_transfer(bool write, unsigned sector, void *data, unsigned bytes)
{
    if (fseek(disk, (long)sector * 512, SEEK_SET) != 0)
        return false;
    if (write)
        return fwrite(data, 1, bytes, disk) == bytes && fflush(disk) == 0;
    return fread(data, 1, bytes, disk) == bytes;
}

static int error(const char *message)
{
    fprintf(stderr, "%s\n", message);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 5)
        return error("Usage: disktool install|upgrade DISK NAME PROGRAM");
    bool upgrade = strcmp(argv[1], "upgrade") == 0;
    if (!upgrade && strcmp(argv[1], "install") != 0)
        return error("Unknown operation.");
    const char *name = argv[3];
    size_t length = strlen(name);
    if (!length || length >= NAME_SIZE)
        return error("Use a program name of 1 to 31 characters.");
    for (size_t i = 0; i < length; ++i)
        if ((unsigned char)name[i] < 33 || (unsigned char)name[i] > 126)
            return error("Use a printable name without spaces.");

    disk = fopen(argv[2], "r+b");
    if (!disk || fseek(disk, 0, SEEK_END) != 0)
        return error("Cannot open disk.");
    disk_bytes = ftell(disk);
    if ((disk_bytes != LEGACY_BYTES && disk_bytes != DISK_BYTES) || !store_load())
        return error("Unrecognized or damaged disk.");
    if (ftruncate(fileno(disk), DISK_BYTES) != 0)
        return error("Cannot extend disk.");

    const struct file *files = store_files();
    unsigned slot = FILE_COUNT;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (strcmp(files[i].name, name) == 0) {
            if (upgrade)
                return 0; /* Preserve an existing file with the sample name. */
            if (!store_program_size(i))
                return error("A text file already has that name.");
            slot = i;
            break;
        }
        if (!files[i].name[0] && slot == FILE_COUNT)
            slot = i;
    }
    if (slot == FILE_COUNT)
        return upgrade ? 0 : error("Storage is full.");

    FILE *source = fopen(argv[4], "rb");
    if (!source)
        return error("Cannot open program.");
    size_t size = fread(image, 1, sizeof(image), source);
    int extra = fgetc(source);
    struct program program;
    if (extra != EOF || ferror(source) || !program_parse(image, size, &program))
        return error("Unsupported executable. Supply a Solin ARM64 ELF up to 16 KiB.");
    if (!store_install(slot, name, image, size) || fclose(disk) != 0)
        return error("Program installation failed.");
    return 0;
}
