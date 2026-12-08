/* Host-side image preparation uses the guest filesystem and ELF parser. */
#include "block.h"
#include "kernel_image.h"
#include "program.h"
#include "slots.h"
#include "store.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

static FILE *disk;
static long disk_bytes;
static uint8_t input[FILE_MAX];
_Static_assert(sizeof(input) >= BOOT_IMAGE_MAX, "disktool kernel input buffer");

bool block_init(unsigned sectors)
{
    return disk_bytes >= (long)sectors * 512;
}

bool block_transfer(bool write, unsigned sector, void *data, unsigned bytes)
{
    if (fseek(disk, (long)sector * 512, SEEK_SET) != 0)
        return false;
    if (write) {
        /* Persist staged blocks before publishing a checkpoint, as the guest's
           write-through device does. */
        bool checkpoint = sector < 2 * SNAPSHOT_BYTES / 512 ||
                          (sector >= BOOT_METADATA_SECTOR && sector < BOOT_METADATA_SECTOR + 2);
        if (checkpoint && fsync(fileno(disk)) != 0)
            return false;
        return fwrite(data, 1, bytes, disk) == bytes && fflush(disk) == 0 &&
               (!checkpoint || fsync(fileno(disk)) == 0);
    }
    return fread(data, 1, bytes, disk) == bytes;
}

static int error(const char *message)
{
    fprintf(stderr, "%s\n", message);
    return 1;
}

static int create_disk(const char *dest, const char *legacy)
{
    void *original = MAP_FAILED;
    unsigned size = 0;
    if (legacy) {
        FILE *old = fopen(legacy, "rb");
        if (!old)
            return error("Cannot open old disk.");
        struct stat source, target;
        if (fstat(fileno(old), &source) != 0 || !S_ISREG(source.st_mode) ||
            source.st_size <= 0 || source.st_size >= DISK_BYTES)
            return error("Unrecognized or damaged old disk.");
        if (stat(dest, &target) == 0 && target.st_dev == source.st_dev && target.st_ino == source.st_ino)
            return error("Use a separate destination for migration.");
        size = source.st_size;
        original = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fileno(old), 0);
        fclose(old);
        if (original == MAP_FAILED)
            return error("Cannot read old disk.");
    }
    disk = fopen(dest, "w+b");
    if (!disk || ftruncate(fileno(disk), DISK_BYTES) != 0)
        return error("Cannot create disk.");
    disk_bytes = DISK_BYTES;
    if (!store_load())
        return error("Cannot initialize disk.");
    if (legacy) {
        bool migrated = store_import_legacy(original, size);
        munmap(original, size);
        if (!migrated)
            return error("Unrecognized or damaged old disk.");
    } else if (!store_set_system_release(0) || !store_set_system_release(0)) {
        return error("Cannot initialize disk.");
    }
    return store_check() && fsync(fileno(disk)) == 0 && fclose(disk) == 0
        ? 0 : error("Cannot finish disk.");
}

static int rename_file(const char *from, const char *to)
{
    struct path source, destination;
    const char *reason = store_lookup(from, false, &source);
    if (!reason)
        reason = store_lookup(to, false, &destination);
    if (reason)
        return error(reason);
    if (store_package_protected(&source) || store_package_protected(&destination))
        return error("Use pkg to change an installed package.");
    return store_rename(&source, &destination) && fclose(disk) == 0
        ? 0 : error("Rename failed.");
}

static int boot_status(void)
{
    struct boot_state state;
    if (!boot_read_state(&state))
        return error("Boot metadata unavailable.");
    char confirmed = 'A' + state.confirmed;
    if (state.phase == BOOT_CONFIRMED)
        printf("confirmed %c\n", confirmed);
    else
        printf("%s %c (confirmed %c)\n", state.phase == BOOT_PENDING ? "pending" : "attempted",
               'A' + (state.confirmed ^ 1), confirmed);
    return 0;
}

static int install_kernel(const char *path, bool seed)
{
    struct boot_state state;
    if (seed && disk_bytes == BOOT_DISK_BYTES && boot_read_state(&state))
        return 0;
    if (seed && disk_bytes != DISK_BYTES)
        return error("Cannot initialize the damaged boot area.");
    if (!seed && (disk_bytes != BOOT_DISK_BYTES || !boot_read_state(&state)))
        return error("Boot metadata unavailable.");
    if (!seed && state.phase != BOOT_CONFIRMED)
        return error("Boot the existing kernel trial before installing another.");
    if (!seed && !boot_read_image(&state, state.confirmed, NULL))
        return error("Confirmed kernel is damaged. Boot to recover before installing another.");
    FILE *source = fopen(path, "rb");
    if (!source)
        return error("Cannot open kernel ELF.");
    size_t size = fread(input, 1, BOOT_IMAGE_MAX, source);
    bool readable = fgetc(source) == EOF && !ferror(source);
    fclose(source);
    struct kernel_image image;
    size_t headers = size < BOOT_CHUNK_BYTES ? size : BOOT_CHUNK_BYTES;
    if (!readable || !kernel_image_parse(input, headers, size, &image))
        return error("Invalid Solin ARM64 kernel ELF or kernel exceeds 2 MiB.");
    uint32_t now = (uint32_t)time(NULL);
    if (seed) {
        struct path directory;
        if (store_lookup("/boot", false, &directory) ||
            (directory.slot == NO_SLOT && !store_put(&directory, "", true, now)) ||
            (directory.slot != NO_SLOT && !store_directory(directory.slot)))
            return error("Cannot create the /boot directory for kernel images.");
        for (unsigned i = 0; i < 2; ++i) {
            struct path target;
            if (store_lookup(boot_image_path(i), false, &target) || target.slot != NO_SLOT) {
                fprintf(stderr, "Cannot reserve existing path %s for a boot image.\n", boot_image_path(i));
                return 1;
            }
        }
    }

    unsigned index = seed ? 0 : state.confirmed ^ 1;
    struct path destination;
    if (store_lookup(boot_image_path(index), false, &destination) ||
        !store_write_file(&destination, input, size, false, now))
        return error("Cannot write the kernel image file.");
    if (seed && ftruncate(fileno(disk), BOOT_DISK_BYTES) != 0)
        return error("Cannot allocate boot metadata.");
    struct boot_image slot = {size, boot_image_checksum(input, size)};
    if (!(seed ? boot_seed(&slot) : boot_stage(&state, &slot)) || fclose(disk) != 0)
        return error("Kernel installation failed.");
    return 0;
}

/* Kernel trials and managed releases own the boot tree. The data importer
   accepts normalized paths from store_lookup, including paths using "..". */
static bool inside_boot_tree(const struct path *path)
{
    const char *name = path->name;
    unsigned parent = path->parent;
    while (parent != ROOT_SLOT) {
        name = store_files()[parent].name;
        parent = store_parent(parent);
    }
    return !strcmp(name, "boot");
}

/* Offline enrollment must never follow a link when setting an account's owner. */
static int file_permissions(const char *name, const char *attributes)
{
    struct path path;
    const char *suffix;
    const char *reason = store_walk_at(ROOT_SLOT, name, false, false, &path, &suffix);
    if (reason || suffix || path.slot == ROOT_SLOT)
        return error("Choose a path with ordinary parent directories.");
    if (path.slot == NO_SLOT)
        return 3;
    struct store_metadata metadata = store_metadata(path.slot);
    if (!attributes) {
        printf("%s %u:%u:%03o\n", metadata.symlink ? "link" : store_directory(path.slot) ? "dir" :
               store_socket(path.slot) ? "socket" : "file",
               metadata.uid, metadata.gid, store_permissions(path.slot, metadata));
        return 0;
    }
    unsigned long fields[3];
    if (metadata.symlink || inside_boot_tree(&path) || store_package_protected(&path) ||
        strspn(attributes, "0123456789:") != strlen(attributes))
        return error("Choose an ordinary unmanaged entry and supply UID:GID:MODE.");
    for (unsigned i = 0; i < 3; ++i) {
        char *end;
        errno = 0;
        fields[i] = strtoul(attributes, &end, i == 2 ? 8 : 10);
        if (errno || end == attributes ||
            fields[i] > (i == 2 ? (store_directory(path.slot) ? 01777u : 0777u) : UINT32_MAX - 1) ||
            *end != (i == 2 ? '\0' : ':'))
            return error("Supply numeric UID:GID:MODE with mode in octal.");
        if (i < 2)
            attributes = end + 1;
    }
    metadata.uid = fields[0];
    metadata.gid = fields[1];
    metadata.mode = fields[2];
    return store_set_metadata(path.slot, &metadata) && fclose(disk) == 0
        ? 0 : error("Cannot update permissions.");
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "create") == 0 && (argc == 3 || argc == 4))
        return create_disk(argv[2], argc == 4 ? argv[3] : NULL);
    if (argc < 3 || argc > 5)
        return error("Usage: disktool OPERATION DISK [PATH [INPUT]]");
    bool check = argc == 3 && strcmp(argv[1], "check") == 0;
    bool release = argc == 3 && strcmp(argv[1], "release") == 0;
    bool status = argc == 3 && strcmp(argv[1], "boot-status") == 0;
    bool upgrade_slot = argc == 3 && strcmp(argv[1], "factory-upgrade-slot") == 0;
    bool boot_install = argc == 4 && strcmp(argv[1], "boot-install") == 0;
    bool boot_seed_image = argc == 4 && strcmp(argv[1], "boot-seed") == 0;
    bool extract = strcmp(argv[1], "extract") == 0;
    bool attributes = argc == 4 && strcmp(argv[1], "stat") == 0;
    disk = fopen(argv[2], check || release || extract || attributes || status || upgrade_slot ? "rb" : "r+b");
    if (!disk || fseek(disk, 0, SEEK_END) != 0)
        return error("Cannot open disk.");
    disk_bytes = ftell(disk);
    if (disk_bytes != DISK_BYTES && disk_bytes != BOOT_DISK_BYTES)
        return error("Unrecognized or damaged disk.");
    if (upgrade_slot) {
        struct boot_state state;
        if (!boot_read_state(&state))
            return error("Boot metadata unavailable.");
        if (state.phase == BOOT_CONFIRMED && !state.managed_userland)
            puts(state.confirmed ? "b" : "a");
        return 0;
    }
    if (status)
        return boot_status();
    if (!store_load())
        return error("Unrecognized or damaged disk.");
    if (attributes || (argc == 5 && strcmp(argv[1], "set-permissions") == 0))
        return file_permissions(argv[3], attributes ? NULL : argv[4]);
    if (boot_install || boot_seed_image)
        return install_kernel(argv[3], boot_seed_image);
    if (check) {
        if (!store_check())
            return error("Filesystem consistency check failed.");
        printf("Filesystem is consistent. %u allocated blocks.\n", store_allocated_blocks());
        return 0;
    }
    if (release) {
        printf("%u\n", store_system_release());
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "mark-release") == 0)
        return store_set_system_release(35) && fclose(disk) == 0 ? 0 : error("Cannot mark system release.");
    if (argc == 5 && strcmp(argv[1], "rename") == 0)
        return rename_file(argv[3], argv[4]);
    bool symlink = strcmp(argv[1], "symlink") == 0;
    bool directory = strcmp(argv[1], "mkdir") == 0;
    bool install_file = strcmp(argv[1], "install-file") == 0;
    bool replace_source = install_file || strcmp(argv[1], "replace-source") == 0;
    bool regular = strcmp(argv[1], "source") == 0 || replace_source;
    bool boot_program = strcmp(argv[1], "seed-boot") == 0;
    bool preserve = boot_program || (regular && !replace_source) || directory || strcmp(argv[1], "seed") == 0;
    if ((!symlink && !preserve && !replace_source && !extract && strcmp(argv[1], "install") != 0) ||
        argc != (directory || extract ? 4 : 5))
        return error("Unknown operation or missing argument.");
    const char *name = argv[3];
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 32 || *p > 126)
            return error("Use a printable path.");
    struct path path;
    const char *reason = store_lookup(name, directory, &path);
    if (reason)
        return error(reason);
    if (symlink) {
        const char *target = argv[4];
        if (path.slot != NO_SLOT) {
            char current[SOLIN_PATH_MAX];
            int length = store_readlink(path.slot, current, sizeof(current));
            if (length >= 0 && (size_t)length == strlen(target) && !memcmp(current, target, length))
                return 0;
            return error("A different entry occupies the required symlink path.");
        }
        if (inside_boot_tree(&path) || store_package_protected(&path))
            return error("Choose a link outside the boot tree and installed packages.");
        return store_create_symlink(&path, target, (uint32_t)time(NULL), 0, 0) && fclose(disk) == 0
            ? 0 : error("Cannot create symlink.");
    }
    if (install_file && (inside_boot_tree(&path) || store_program_size(path.slot)))
        return error("Choose a data file outside the boot tree.");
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
        /* Linux images above the native executable limit use an ordinary extent
           so older kernels can still mount this disk after a trial rollback. */
        struct program previous;
        int previous_size = (!regular && store_file_size(path.slot) > PROGRAM_MAX)
            ? store_read_file(path.slot, input, sizeof(input)) : -1;
        bool linux_image = previous_size > 0 && program_parse(input, previous_size, &previous) &&
                           previous.abi == PROGRAM_LINUX;
        if (store_directory(path.slot) || (!replace_source && !store_program_size(path.slot) && !linux_image))
            return error("An existing file or directory already has that name.");
    } else if (store_full()) {
        return error("Storage is full.");
    }
    if (store_package_protected(&path))
        return error("Use pkg to change an installed package.");
    uint32_t now = (uint32_t)time(NULL);
    if (directory)
        return store_put(&path, "", true, now) && fclose(disk) == 0 ? 0 : error("Cannot create directory.");
    FILE *source = fopen(argv[4], "rb");
    if (!source)
        return error("Cannot open input.");
    size_t size = fread(input, 1, FILE_MAX, source);
    if (fgetc(source) != EOF || ferror(source))
        return error("Unreadable input or file exceeds 8 MiB.");
    struct program program;
    if (!regular && (!program_parse(input, size, &program) ||
                     (size > PROGRAM_MAX && program.abi != PROGRAM_LINUX)))
        return error("Unsupported executable. Supply a native Solin ELF or a supported Linux AArch64 ELF.");
    if (!store_write_file(&path, input, size, !regular && size <= PROGRAM_MAX, now))
        return error(store_out_of_space() ? "Storage is full." : "File installation failed.");
    if (fclose(disk) != 0)
        return error("File installation failed.");
    return 0;
}
