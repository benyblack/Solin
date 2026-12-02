#include "file_syscalls.h"
#include "kernel_boot.h"
#include "program.h"
#include "slots.h"
#include "solin.h"
#include "store.h"
#include "user_abi.h"
#include <string.h>

_Static_assert(FILE_COUNT * NAME_SIZE < SOLIN_CWD_MAX, "absolute cwd buffer size");
_Static_assert(NAME_SIZE == SOLIN_NAME_MAX, "directory entry name size");

long user_path(uintptr_t address, bool directory_suffix, struct path *path)
{
    char name[SOLIN_PATH_MAX];
    for (unsigned i = 0; i < sizeof(name); ++i) {
        if (!user_range(address + i, 1, false))
            return SOLIN_FILE_INVALID;
        name[i] = *(const char *)(address + i);
        if (name[i] == 0) {
            const char *reason = process_lookup(name, directory_suffix, path);
            if (!reason)
                return 0;
            if (strcmp(reason, "Directory not found.") == 0)
                return SOLIN_FILE_PARENT_MISSING;
            if (strcmp(reason, "Not a directory.") == 0)
                return SOLIN_FILE_NOT_DIRECTORY;
            if (strcmp(reason, "Path component exceeds 31 characters.") == 0)
                return SOLIN_FILE_NAME_TOO_LONG;
            return SOLIN_FILE_INVALID;
        }
    }
    return SOLIN_FILE_NAME_TOO_LONG;
}

static unsigned directory_child(unsigned directory, unsigned index)
{
    const struct file *files = store_files();
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (files[i].name[0] && store_parent(i) == directory) {
            if (index == 0)
                return i;
            --index;
        }
    }
    return NO_SLOT;
}

static long file_read_call(unsigned slot, uintptr_t buffer, size_t capacity)
{
    if (store_directory(slot))
        return SOLIN_FILE_IS_DIRECTORY;
    if (capacity && !user_range(buffer, capacity, true))
        return SOLIN_FILE_INVALID;
    unsigned size = store_file_size(slot);
    if (size > capacity)
        return SOLIN_FILE_BUFFER_SMALL;
    if (!size)
        return 0;
    int bytes = store_read_file(slot, (void *)buffer, size);
    return bytes < 0 ? SOLIN_FILE_IO : bytes;
}

long file_mutation_error(void)
{
    return store_out_of_space() ? SOLIN_FILE_FULL : SOLIN_FILE_IO;
}

static long file_write_call(const struct path *path, uintptr_t buffer, size_t size, unsigned long flags)
{
    if (store_directory(path->slot))
        return SOLIN_FILE_IS_DIRECTORY;
    if (size > (flags == 1 ? PROGRAM_MAX : FILE_MAX) || flags > 1 || (size && !user_range(buffer, size, false)))
        return SOLIN_FILE_INVALID;
    if (flags == 1) {
        struct program program;
        if (!size || !program_parse((const void *)buffer, size, &program))
            return SOLIN_FILE_BAD_EXECUTABLE;
    }
    if (path->slot == NO_SLOT && store_full())
        return SOLIN_FILE_FULL;
    if (!store_write_file(path, size ? (const void *)buffer : "", size, flags == 1, wall_seconds()))
        return file_mutation_error();
    return size;
}

static long dir_entry_call(unsigned directory, unsigned index, uintptr_t buffer, unsigned capacity)
{
    if (!store_directory(directory))
        return SOLIN_FILE_NOT_DIRECTORY;
    unsigned slot = directory_child(directory, index);
    if (slot == NO_SLOT)
        return 0;
    const char *name = store_files()[slot].name;
    size_t length = 0;
    while (length < NAME_SIZE && name[length])
        ++length;
    if (length == NAME_SIZE)
        return SOLIN_FILE_IO;
    if (capacity <= length)
        return SOLIN_FILE_BUFFER_SMALL;
    if (!user_range(buffer, capacity, true))
        return SOLIN_FILE_INVALID;
    memcpy((void *)buffer, name, length + 1);
    return length;
}

static long file_stat_call(unsigned slot, uintptr_t buffer, unsigned index)
{
    if (index != SOLIN_FILE_SELF) {
        if (!store_directory(slot))
            return SOLIN_FILE_NOT_DIRECTORY;
        slot = directory_child(slot, index);
        if (slot == NO_SLOT)
            return 0;
    }
    struct solin_file_info info = {
        .size = store_file_size(slot),
        .modified = store_modified(slot),
        .kind = store_directory(slot) ? SOLIN_FILE_DIRECTORY :
                store_program_size(slot) ? SOLIN_FILE_EXECUTABLE : SOLIN_FILE_DATA,
    };
    if (!user_range(buffer, sizeof(info), true))
        return SOLIN_FILE_INVALID;
    if (slot != ROOT_SLOT)
        memcpy(info.name, store_files()[slot].name, sizeof(info.name));
    memcpy((void *)buffer, &info, sizeof(info));
    return 1;
}

static long rename_call(const struct path *source, uintptr_t destination)
{
    struct path target;
    long result = user_path(destination, false, &target);
    if (result < 0)
        return result;
    if (kernel_boot_protected(&target) || store_package_protected(&target))
        return SOLIN_FILE_BUSY;
    if (source->slot == ROOT_SLOT || target.slot == ROOT_SLOT)
        return SOLIN_FILE_ROOT;
    if (source->directory_alias || target.directory_alias)
        return SOLIN_FILE_DIRECTORY_ALIAS;
    if (source->slot == target.slot)
        return 0;
    bool directory = store_directory(source->slot);
    if (target.slot != NO_SLOT) {
        if (directory != store_directory(target.slot))
            return directory ? SOLIN_FILE_NOT_DIRECTORY : SOLIN_FILE_IS_DIRECTORY;
        if (directory && store_has_children(target.slot))
            return SOLIN_FILE_NOT_EMPTY;
        if (directory && process_uses_directory(target.slot))
            return SOLIN_FILE_BUSY;
    }
    if (directory) {
        for (unsigned parent = target.parent; parent != ROOT_SLOT; parent = store_parent(parent))
            if (parent == source->slot)
                return SOLIN_FILE_INVALID;
    }
    return store_rename(source, &target) ? 0 : file_mutation_error();
}

static bool package_field(const char *text, unsigned capacity, bool version)
{
    for (unsigned i = 0; i < capacity; ++i) {
        char c = text[i];
        if (!c)
            return i != 0;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            (version && c >= 'A' && c <= 'Z') ||
            (i && (c == '-' || c == '_' || (version && (c == '.' || c == '+')))))
            continue;
        return false;
    }
    return false;
}

static bool reserved_package_command(const char *name)
{
    /* Shell syntax and builtins take precedence over a command in /bin. */
    static const char *const reserved[] = {"cd", "pwd", "help", "kill", "exit", "run", "pkg"};
    for (unsigned i = 0; i < sizeof(reserved) / sizeof(*reserved); ++i)
        if (!strcmp(name, reserved[i]))
            return true;
    for (unsigned i = 0; i < BOOT_RELEASE_COUNT; ++i)
        if (!strcmp(name, boot_release_name(i)))
            return true;
    return false;
}

static long package_mutation(unsigned long call, uintptr_t address, uintptr_t elf, size_t size)
{
    struct solin_pkg_info info;
    if (!user_range(address, sizeof(info), false))
        return SOLIN_FILE_INVALID;
    memcpy(&info, (const void *)address, sizeof(info));
    if (!package_field(info.name, sizeof(info.name), false))
        return SOLIN_FILE_INVALID;
    if (call == SOLIN_SYS_PKG_REMOVE)
        return store_package_remove(info.name);
    if (reserved_package_command(info.name))
        return SOLIN_FILE_EXISTS;

    if (!package_field(info.version, sizeof(info.version), true) ||
        !size || size > PROGRAM_MAX || !user_range(elf, size, false))
        return SOLIN_FILE_INVALID;
    struct program program;
    if (!program_parse((const void *)elf, size, &program))
        return SOLIN_FILE_BAD_EXECUTABLE;
    return store_package_install(&info, (const void *)elf, size, wall_seconds());
}

long file_syscall(unsigned long call, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3)
{
    if (call == SOLIN_SYS_FS_CHECK)
        return store_check() ? (long)store_allocated_blocks() : SOLIN_FILE_IO;
    if (call == SOLIN_SYS_PKG_LIST) {
        if (a1 > SOLIN_PKG_LIST_LIMIT || !user_range(a0, a1 * sizeof(struct solin_pkg_info), true))
            return SOLIN_FILE_INVALID;
        return store_package_list((struct solin_pkg_info *)a0, a1);
    }
    if (call == SOLIN_SYS_PKG_INSTALL || call == SOLIN_SYS_PKG_REMOVE)
        return package_mutation(call, a0, a1, a2);
    struct path path;
    long result = user_path(a0, call == SOLIN_SYS_MKDIR, &path);
    if (result < 0)
        return result;
    if ((call == SOLIN_SYS_FILE_WRITE || call == SOLIN_SYS_MKDIR || call == SOLIN_SYS_TOUCH ||
         call == SOLIN_SYS_REMOVE || call == SOLIN_SYS_RENAME) &&
        (kernel_boot_protected(&path) || store_package_protected(&path)))
        return SOLIN_FILE_BUSY;
    if (call == SOLIN_SYS_FILE_WRITE)
        return file_write_call(&path, a1, a2, a3);
    if (call == SOLIN_SYS_MKDIR || (call == SOLIN_SYS_TOUCH && path.slot == NO_SLOT)) {
        if (path.slot != NO_SLOT)
            return SOLIN_FILE_EXISTS;
        if (store_full())
            return SOLIN_FILE_FULL;
        return store_put(&path, "", call == SOLIN_SYS_MKDIR, wall_seconds()) ? 0 : file_mutation_error();
    }
    if (path.slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    switch (call) {
    case SOLIN_SYS_RENAME:
        return rename_call(&path, a1);
    case SOLIN_SYS_FILE_READ:
        return file_read_call(path.slot, a1, a2);
    case SOLIN_SYS_DIR_ENTRY:
        return dir_entry_call(path.slot, a1, a2, a3);
    case SOLIN_SYS_FILE_STAT:
        return file_stat_call(path.slot, a1, a2);
    case SOLIN_SYS_TOUCH:
        if (path.slot == ROOT_SLOT)
            return SOLIN_FILE_ROOT;
        return store_touch(path.slot, wall_seconds()) ? 0 : file_mutation_error();
    case SOLIN_SYS_REMOVE:
        if (path.slot == ROOT_SLOT)
            return SOLIN_FILE_ROOT;
        if (store_directory(path.slot)) {
            if (path.directory_alias)
                return SOLIN_FILE_DIRECTORY_ALIAS;
            if (store_has_children(path.slot))
                return SOLIN_FILE_NOT_EMPTY;
            if (process_uses_directory(path.slot))
                return SOLIN_FILE_BUSY;
        }
        return store_remove(path.slot) ? 0 : file_mutation_error();
    default:
        return SOLIN_FILE_INVALID;
    }
}
