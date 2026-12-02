/* Host-side image preparation uses the guest filesystem and ELF parser. */
#include "block.h"
#include "program.h"
#include "store.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

static FILE *disk;
static long disk_bytes;
static uint8_t input[PROGRAM_MAX];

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

static int create_disk(const char *dest, const char *legacy)
{
    disk = fopen(dest, "wb");
    if (!disk || ftruncate(fileno(disk), DISK_BYTES) != 0)
        return error("Cannot create disk.");
    if (legacy) {
        static uint8_t original[520 * 1024];
        FILE *old = fopen(legacy, "rb");
        if (!old)
            return error("Cannot open old disk.");
        size_t bytes = fread(original, 1, sizeof(original), old);
        if (fgetc(old) != EOF || ferror(old) || !store_import_legacy(original, bytes))
            return error("Unrecognized or damaged old disk.");
        fclose(old);
    }
    return fclose(disk) == 0 ? 0 : error("Cannot finish disk.");
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "create") == 0 && (argc == 3 || argc == 4))
        return create_disk(argv[2], argc == 4 ? argv[3] : NULL);
    if (argc < 3 || argc > 5)
        return error("Usage: disktool OPERATION DISK [PATH [INPUT]]");
    disk = fopen(argv[2], "r+b");
    if (!disk || fseek(disk, 0, SEEK_END) != 0)
        return error("Cannot open disk.");
    disk_bytes = ftell(disk);
    if (disk_bytes != DISK_BYTES || !store_load())
        return error("Unrecognized or damaged disk.");
    if (argc == 3 && strcmp(argv[1], "release") == 0) {
        printf("%u\n", store_system_release());
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "mark-release") == 0)
        return store_set_system_release(1) && fclose(disk) == 0 ? 0 : error("Cannot mark system release.");
    bool directory = strcmp(argv[1], "mkdir") == 0;
    bool extract = strcmp(argv[1], "extract") == 0;
    bool replace_source = strcmp(argv[1], "replace-source") == 0;
    bool regular = strcmp(argv[1], "source") == 0 || replace_source;
    bool boot_program = strcmp(argv[1], "seed-boot") == 0;
    bool preserve = boot_program || (regular && !replace_source) || directory || strcmp(argv[1], "seed") == 0;
    if ((!preserve && !replace_source && !extract && strcmp(argv[1], "install") != 0) ||
        argc != (directory || extract ? 4 : 5))
        return error("Unknown operation or missing argument.");
    const char *name = argv[3];
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 33 || *p > 126)
            return error("Use a printable path without spaces.");
    struct path path;
    const char *reason = store_lookup(name, directory, &path);
    if (reason)
        return error(reason);
    if (extract) {
        if (path.slot == NO_SLOT || store_directory(path.slot))
            return 3;
        int n = store_read_file(path.slot, input, sizeof(input));
        if (n < 0 || fwrite(input, 1, n, stdout) != (size_t)n || fflush(stdout) != 0)
            return error("Cannot read stored file.");
        return 0;
    }
    if (path.slot != NO_SLOT) {
        if (directory && !store_directory(path.slot))
            return error("A file occupies the required directory path.");
        if (boot_program && !store_program_size(path.slot)) {
            fprintf(stderr, "Cannot install the boot program %s, which already exists as data.\n", name);
            return 1;
        }
        if (preserve)
            return 0;
        if (store_directory(path.slot) || (!replace_source && !store_program_size(path.slot)))
            return error("An existing file or directory already has that name.");
    } else if (store_full()) {
        return error("Storage is full.");
    }
    uint32_t now = (uint32_t)time(NULL);
    if (directory)
        return store_put(&path, "", true, now) && fclose(disk) == 0 ? 0 : error("Cannot create directory.");
    FILE *source = fopen(argv[4], "rb");
    if (!source)
        return error("Cannot open input.");
    size_t size = fread(input, 1, sizeof(input), source);
    if (fgetc(source) != EOF || ferror(source))
        return error("Unreadable input or file exceeds 512 KiB.");
    struct program program;
    if (!regular && !program_parse(input, size, &program))
        return error("Unsupported executable. Supply a Solin ARM64 ELF.");
    if (!store_write_file(&path, input, size, !regular, now) || fclose(disk) != 0)
        return error("File installation failed.");
    return 0;
}
