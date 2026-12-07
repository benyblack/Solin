#include "file_syscalls.h"
#include "kernel_boot.h"
#include "package_paths.h"
#include "program.h"
#include "slots.h"
#include "solin.h"
#include "store.h"
#include "user_abi.h"
#include <string.h>

_Static_assert(offsetof(struct solin_file_info, name) == offsetof(struct solin_file_info_long, name),
               "legacy file info prefix");
_Static_assert(SOLIN_FILE_COMPARE_LIMIT <= PROGRAM_MAX, "atomic rename comparison buffer size");

static long user_path_lookup(uintptr_t address, bool directory_suffix, bool follow,
                             struct path *path)
{
    char name[SOLIN_PATH_MAX];
    for (unsigned i = 0; i < sizeof(name); ++i) {
        if (!user_range(address + i, 1, false))
            return SOLIN_FILE_INVALID;
        name[i] = *(const char *)(address + i);
        if (name[i] == 0) {
            const char *reason = follow ? process_follow(name, directory_suffix, path) :
                process_lookup(name, directory_suffix, path);
            if (!reason)
                return 0;
            if (strcmp(reason, "Directory not found.") == 0)
                return SOLIN_FILE_PARENT_MISSING;
            if (strcmp(reason, "Not a directory.") == 0)
                return SOLIN_FILE_NOT_DIRECTORY;
            if (strcmp(reason, STORE_NAME_TOO_LONG) == 0)
                return SOLIN_FILE_NAME_TOO_LONG;
            return SOLIN_FILE_INVALID;
        }
    }
    return SOLIN_FILE_NAME_TOO_LONG;
}

long user_path(uintptr_t address, bool directory_suffix, struct path *path)
{
    return user_path_lookup(address, directory_suffix, false, path);
}

long user_path_follow(uintptr_t address, bool directory_suffix, struct path *path)
{
    return user_path_lookup(address, directory_suffix, true, path);
}

long user_directory_path(unsigned cwd, uintptr_t address, size_t capacity)
{
    const struct file *files = store_files();
    size_t length = 0;
    for (unsigned slot = cwd; slot != ROOT_SLOT; slot = store_parent(slot))
        length += 1 + strlen(files[slot].name);
    if (!length)
        length = 1;
    if (capacity <= length)
        return SOLIN_FILE_BUFFER_SMALL;
    if (!user_range(address, length + 1, true))
        return SOLIN_FILE_INVALID;

    char *buffer = (void *)address;
    size_t cursor = length;
    buffer[cursor] = 0;
    for (unsigned slot = cwd; slot != ROOT_SLOT; slot = store_parent(slot)) {
        size_t bytes = strlen(files[slot].name);
        cursor -= bytes;
        memcpy(buffer + cursor, files[slot].name, bytes);
        buffer[--cursor] = '/';
    }
    if (cwd == ROOT_SLOT)
        buffer[0] = '/';
    return length;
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

static long file_write_call(const struct path *path, uintptr_t buffer, size_t size, unsigned long flags,
                            bool preserve_open)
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
    const void *data = size ? (const void *)buffer : "";
    uint32_t now = wall_seconds();
    bool published = preserve_open ? store_publish_data(path, data, size, now)
                                   : store_write_file(path, data, size, flags == 1, now);
    if (!published)
        return file_mutation_error();
    return size;
}

static long service_archive_write_call(const struct path *destination, uintptr_t buffer,
                                       size_t size, uintptr_t root_path)
{
    struct path root;
    long result = user_path(root_path, false, &root);
    if (result != SOLIN_FILE_PARENT_MISSING) {
        if (result < 0)
            return result;
        if (root.parent == destination->parent && !strcmp(root.name, destination->name))
            return SOLIN_FILE_ROOT;
        unsigned slot = destination->parent;
        while (slot < FILE_COUNT) {
            if (slot == root.slot)
                return SOLIN_FILE_ROOT;
            slot = store_parent(slot);
        }
    }
    if (kernel_boot_protected(destination) || store_package_protected(destination))
        return SOLIN_FILE_BUSY;
    return file_write_call(destination, buffer, size, 0, true);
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

static long file_stat_call(unsigned slot, uintptr_t buffer, unsigned index, bool long_name)
{
    if (index != SOLIN_FILE_SELF) {
        if (!store_directory(slot))
            return SOLIN_FILE_NOT_DIRECTORY;
        slot = directory_child(slot, index);
        if (slot == NO_SLOT)
            return 0;
    }
    struct solin_file_info_long info = {
        .size = store_file_size(slot),
        .modified = store_modified(slot),
        .kind = store_directory(slot) ? SOLIN_FILE_DIRECTORY :
                store_executable(slot) ? SOLIN_FILE_EXECUTABLE : SOLIN_FILE_DATA,
    };
    unsigned size = long_name ? sizeof(info) : sizeof(struct solin_file_info);
    if (!user_range(buffer, size, true))
        return SOLIN_FILE_INVALID;
    if (slot != ROOT_SLOT) {
        const char *name = store_files()[slot].name;
        unsigned length = strlen(name);
        if (!long_name && length >= SOLIN_NAME_MAX)
            return SOLIN_FILE_NAME_TOO_LONG;
        memcpy(info.name, name, length + 1);
    }
    memcpy((void *)buffer, &info, size);
    return 1;
}

static long rename_compare(unsigned slot, uintptr_t expected, size_t size, uint8_t *scratch)
{
    if (!expected) {
        if (size)
            return SOLIN_FILE_INVALID;
        return slot == NO_SLOT ? 0 : SOLIN_FILE_CHANGED;
    }
    if (size > SOLIN_FILE_COMPARE_LIMIT || (size && !user_range(expected, size, false)))
        return SOLIN_FILE_INVALID;
    if (slot == NO_SLOT || store_directory(slot) || store_symlink(slot) || store_file_size(slot) != size)
        return SOLIN_FILE_CHANGED;
    if (store_read_file(slot, scratch, size) != (int)size)
        return SOLIN_FILE_IO;
    const uint8_t *bytes = (const uint8_t *)expected;
    for (size_t i = 0; i < size; ++i)
        if (scratch[i] != bytes[i])
            return SOLIN_FILE_CHANGED;
    return 0;
}

long file_create_entry(const struct path *path, bool directory)
{
    if (kernel_boot_protected(path) || store_package_protected(path))
        return SOLIN_FILE_BUSY;
    if (path->slot != NO_SLOT)
        return SOLIN_FILE_EXISTS;
    if (store_full())
        return SOLIN_FILE_FULL;
    return store_put(path, "", directory, wall_seconds()) ? 0 : file_mutation_error();
}

long file_remove_path(const struct path *path)
{
    unsigned slot = path->slot;
    if (slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (kernel_boot_protected(path) || store_package_protected(path))
        return SOLIN_FILE_BUSY;
    if (slot == ROOT_SLOT)
        return SOLIN_FILE_ROOT;
    if (store_directory(slot)) {
        if (path->directory_alias)
            return SOLIN_FILE_DIRECTORY_ALIAS;
        if (store_has_children(slot))
            return SOLIN_FILE_NOT_EMPTY;
        if (process_uses_directory(slot))
            return SOLIN_FILE_BUSY;
    }
    return store_remove(slot) ? 0 : file_mutation_error();
}

static long rename_checked(const struct path *source, const struct path *target, uint8_t *scratch,
                           uintptr_t expected, size_t size)
{
    if (source->slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (kernel_boot_protected(source) || store_package_protected(source) ||
        kernel_boot_protected(target) || store_package_protected(target))
        return SOLIN_FILE_BUSY;
    if (source->slot == ROOT_SLOT || target->slot == ROOT_SLOT)
        return SOLIN_FILE_ROOT;
    if (source->directory_alias || target->directory_alias)
        return SOLIN_FILE_DIRECTORY_ALIAS;
    if (scratch) {
        if (expected && store_symlink(source->slot))
            return SOLIN_FILE_INVALID;
        long result = rename_compare(target->slot, expected, size, scratch);
        if (result < 0)
            return result;
    }
    if (source->slot == target->slot)
        return 0;
    bool directory = store_directory(source->slot);
    if (target->slot != NO_SLOT) {
        if (directory != store_directory(target->slot))
            return directory ? SOLIN_FILE_NOT_DIRECTORY : SOLIN_FILE_IS_DIRECTORY;
        if (directory && store_has_children(target->slot))
            return SOLIN_FILE_NOT_EMPTY;
        if (directory && process_uses_directory(target->slot))
            return SOLIN_FILE_BUSY;
    }
    if (directory) {
        for (unsigned parent = target->parent; parent != ROOT_SLOT; parent = store_parent(parent))
            if (parent == source->slot)
                return SOLIN_FILE_INVALID;
    }
    bool renamed = scratch && expected ? store_replace_file(source, target) : store_rename(source, target);
    return renamed ? 0 : file_mutation_error();
}

long file_rename_paths(const struct path *source, const struct path *target)
{
    return rename_checked(source, target, NULL, 0, 0);
}

static long rename_call(const struct path *source, uintptr_t destination, uint8_t *scratch,
                        uintptr_t expected, size_t size)
{
    struct path target;
    long result = user_path(destination, false, &target);
    return result < 0 ? result : rename_checked(source, &target, scratch, expected, size);
}

static long copy_call(unsigned source, uintptr_t destination, uint8_t *scratch)
{
    struct path target;
    long result = user_path(destination, false, &target);
    if (result < 0)
        return result;
    if (source == ROOT_SLOT)
        return SOLIN_FILE_ROOT;
    if (target.slot != NO_SLOT)
        return SOLIN_FILE_EXISTS;
    if (kernel_boot_protected(&target) || store_package_protected(&target))
        return SOLIN_FILE_BUSY;
    for (unsigned parent = target.parent; parent != ROOT_SLOT; parent = store_parent(parent))
        if (parent == source)
            return SOLIN_FILE_INVALID;
    _Static_assert(sizeof(struct store_copy_work) <= PROGRAM_MAX, "copy scratch fits syscall buffer");
    return store_duplicate_tree(source, &target, (struct store_copy_work *)scratch)
        ? 0 : file_mutation_error();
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
    static const char *const reserved[] = {
        "cd", "pwd", "help", "kill", "exit", "run", "pkg", "pkg-sign", "health", "svc", "svcd",
    };
    for (unsigned i = 0; i < sizeof(reserved) / sizeof(*reserved); ++i)
        if (!strcmp(name, reserved[i]))
            return true;
    for (unsigned i = 0; i < BOOT_RELEASE_COUNT; ++i)
        if (!strcmp(name, boot_release_name(i)))
            return true;
    return false;
}

static struct solin_pkg_install package_plans[SOLIN_PKG_BATCH_LIMIT];
static uint64_t package_trial_owner;

static long package_check_plan(const struct solin_pkg_install *plan, uint8_t scratch[PROGRAM_MAX],
                               unsigned *source)
{
    if (!package_field(plan->info.name, sizeof(plan->info.name), false) ||
        !package_field(plan->info.version, sizeof(plan->info.version), true) ||
        !plan->file_count || plan->file_count > SOLIN_PKG_FILE_LIMIT ||
        plan->dep_count > SOLIN_PKG_DEP_LIMIT)
        return SOLIN_FILE_INVALID;

    for (unsigned i = 0; i < plan->dep_count; ++i) {
        const struct solin_pkg_info *dep = &plan->deps[i];
        if (!package_field(dep->name, sizeof(dep->name), false) ||
            !package_field(dep->version, sizeof(dep->version), true))
            return SOLIN_FILE_INVALID;
        for (unsigned j = 0; j < i; ++j)
            if (!strcmp(dep->name, plan->deps[j].name))
                return SOLIN_FILE_INVALID;
    }

    *source = NO_SLOT;
    if (plan->source[0]) {
        struct path path;
        if (plan->source[0] != '/' || plan->source[SOLIN_PATH_MAX - 1] ||
            store_lookup(plan->source, false, &path))
            return SOLIN_FILE_INVALID;
        if (path.slot == NO_SLOT || store_directory(path.slot))
            return SOLIN_FILE_CHANGED;
        unsigned char digest[SOLIN_PKG_DIGEST_SIZE];
        if (!store_file_sha256(path.slot, digest))
            return SOLIN_FILE_IO;
        for (unsigned i = 0; i < sizeof(digest); ++i)
            if (digest[i] != plan->source_digest[i])
                return SOLIN_FILE_CHANGED;
        *source = path.slot;
    }

    unsigned source_size = store_file_size(*source);
    for (unsigned i = 0; i < plan->file_count; ++i) {
        const struct solin_pkg_file *file = &plan->files[i];
        bool executable = file->kind == SOLIN_FILE_EXECUTABLE;
        if ((!executable && file->kind != SOLIN_FILE_DATA) ||
            !solin_pkg_path_valid(file->path, executable) ||
            file->size > (executable ? PROGRAM_MAX : FILE_MAX) ||
            (executable && !file->size))
            return SOLIN_FILE_INVALID;
        if (executable && reserved_package_command(file->path + sizeof("/bin/") - 1))
            return SOLIN_FILE_EXISTS;

        const void *payload = file->data;
        if (*source == NO_SLOT) {
            if (file->size && !user_range((uintptr_t)payload, file->size, false))
                return SOLIN_FILE_INVALID;
        } else {
            if (file->offset > source_size || file->size > source_size - file->offset)
                return SOLIN_FILE_INVALID;
            if (executable) {
                if (store_read_file_range(*source, scratch, file->offset, file->size) != (int)file->size)
                    return SOLIN_FILE_IO;
                payload = scratch;
            }
        }
        struct program program;
        if (executable && !program_parse(payload, file->size, &program))
            return SOLIN_FILE_BAD_EXECUTABLE;
    }
    return 0;
}

static long package_activate(unsigned count, uintptr_t output, uint8_t scratch[PROGRAM_MAX],
                             const char *executable, const struct solin_restore_spec *restore)
{
    unsigned sources[SOLIN_PKG_BATCH_LIMIT];
    struct solin_pkg_info blocked = {0};
    for (unsigned i = 0; i < count; ++i) {
        long result = package_check_plan(&package_plans[i], scratch, &sources[i]);
        if (result < 0)
            return result;
        for (unsigned j = 0; j < i; ++j)
            if (!strcmp(package_plans[i].info.name, package_plans[j].info.name))
                return SOLIN_FILE_INVALID;
        if (process_uses_directory(store_package_directory(package_plans[i].info.name)))
            return SOLIN_FILE_BUSY;
        if (executable) {
            if (sources[i] == NO_SLOT)
                return SOLIN_FILE_INVALID;
            if (store_package_uses_executable(package_plans[i].info.name, process_uses_executable))
                return SOLIN_FILE_BUSY;
        }
    }
    long result;
    if (executable) {
        if (restore)
            result = store_package_restore(package_plans, sources, count, wall_seconds(), &blocked, restore);
        else
            result = store_package_trial_install(package_plans, sources, count, wall_seconds(), &blocked,
                                                 executable);
        if (result == 0)
            package_trial_owner = process_current_pid();
    } else {
        result = store_package_install(package_plans, sources, count, wall_seconds(), &blocked);
    }
    if (result == SOLIN_FILE_DEPENDENCY && output)
        memcpy((void *)output, &blocked, sizeof(blocked));
    return result;
}

static long package_batch(uintptr_t address, unsigned long count, uintptr_t blocked,
                          uint8_t scratch[PROGRAM_MAX], uintptr_t trial_path, const struct solin_restore_spec *restore)
{
    if (!count || count > SOLIN_PKG_BATCH_LIMIT ||
        !user_range(address, count * sizeof(*package_plans), false) ||
        (blocked && !user_range(blocked, sizeof(struct solin_pkg_info), true)))
        return SOLIN_FILE_INVALID;
    char executable[SOLIN_PATH_MAX];
    if (trial_path) {
        unsigned i = 0;
        for (; i < sizeof(executable); ++i) {
            if (!user_range(trial_path + i, 1, false))
                return SOLIN_FILE_INVALID;
            if (!(executable[i] = *(const char *)(trial_path + i)))
                break;
        }
        if (i == sizeof(executable) || !solin_pkg_path_valid(executable, true))
            return SOLIN_FILE_INVALID;
    }
    memcpy(package_plans, (const void *)address, count * sizeof(*package_plans));
    const char *program = restore ? restore->executable : trial_path ? executable : NULL;
    return package_activate(count, blocked, scratch, program, restore);
}

static long package_restore(uintptr_t address, unsigned long count, uintptr_t blocked,
                            uintptr_t argument, uint8_t scratch[PROGRAM_MAX])
{
    struct solin_restore_spec spec;
    if (!user_range(argument, sizeof(spec), false))
        return SOLIN_FILE_INVALID;
    memcpy(&spec, (const void *)argument, sizeof(spec));
    if (spec.service[sizeof(spec.service) - 1] || !service_package_access(spec.service) ||
        spec.executable[sizeof(spec.executable) - 1] || !solin_pkg_path_valid(spec.executable, true) ||
        spec.stage[sizeof(spec.stage) - 1] || !strcmp(spec.service, "pkg"))
        return SOLIN_FILE_INVALID;
    /* The supervisor validated the service name before it granted this lease. */
    static const char prefix[] = "/var/lib/.restore-";
    for (unsigned i = 0; i < sizeof(prefix) - 1; ++i)
        if (spec.stage[i] != prefix[i])
            return SOLIN_FILE_INVALID;
    const char *suffix = spec.stage + sizeof(prefix) - 1;
    if (!*suffix)
        return SOLIN_FILE_INVALID;
    for (; *suffix; ++suffix)
        if (!((*suffix >= '0' && *suffix <= '9') || (*suffix >= 'a' && *suffix <= 'z') ||
              (*suffix >= 'A' && *suffix <= 'Z')))
            return SOLIN_FILE_INVALID;
    struct path stage, data;
    char data_path[SOLIN_PATH_MAX] = "/var/lib/";
    memcpy(data_path + sizeof("/var/lib/") - 1, spec.service, strlen(spec.service) + 1);
    if (store_lookup(spec.stage, false, &stage) || stage.slot == NO_SLOT ||
        store_lookup(data_path, false, &data) || !store_directory(stage.slot))
        return SOLIN_FILE_INVALID;
    if (process_uses_directory_tree(stage.slot) || process_uses_directory_tree(data.slot))
        return SOLIN_FILE_BUSY;
    return package_batch(address, count, blocked, scratch, 0, &spec);
}

static long package_trial_finish(unsigned long confirm)
{
    if (confirm > 1)
        return SOLIN_FILE_INVALID;
    if (!store_package_trial_pending())
        return SOLIN_FILE_MISSING;
    bool orphaned = !confirm && process_is_service_manager() && !process_pid_alive(package_trial_owner);
    if (process_current_pid() != package_trial_owner && !orphaned)
        return SOLIN_FILE_BUSY;
    long result = store_package_trial_finish(confirm);
    if (result == 0) {
        service_trial_finished(confirm != 0);
        package_trial_owner = 0;
    }
    return result;
}

static long package_mutation(unsigned long call, uintptr_t address, uintptr_t payload, size_t size,
                             uint8_t scratch[PROGRAM_MAX])
{
    struct solin_pkg_info info;
    if (!user_range(address, sizeof(info), false))
        return SOLIN_FILE_INVALID;
    memcpy(&info, (const void *)address, sizeof(info));
    if (!package_field(info.name, sizeof(info.name), false))
        return SOLIN_FILE_INVALID;
    if (call != SOLIN_SYS_PKG_INSTALL) {
        struct solin_pkg_info blocked = {0};
        uintptr_t output = call == SOLIN_SYS_PKG_REMOVE_CHECKED ? payload : 0;
        if (output && !user_range(output, sizeof(blocked), true))
            return SOLIN_FILE_INVALID;
        if (process_uses_directory(store_package_directory(info.name)))
            return SOLIN_FILE_BUSY;
        long result = store_package_remove(info.name, &blocked);
        if (result == SOLIN_FILE_DEPENDENCY && output)
            memcpy((void *)output, &blocked, sizeof(blocked));
        return result;
    }

    if (size > PROGRAM_MAX)
        return SOLIN_FILE_INVALID;
    struct solin_pkg_install *plan = &package_plans[0];
    memset(plan, 0, sizeof(*plan));
    plan->info = info;
    plan->file_count = 1;
    struct solin_pkg_file *file = &plan->files[0];
    memcpy(file->path, "/bin/", sizeof("/bin/") - 1);
    memcpy(file->path + sizeof("/bin/") - 1, info.name, strlen(info.name) + 1);
    file->kind = SOLIN_FILE_EXECUTABLE;
    file->data = (const void *)payload;
    file->size = size;
    return package_activate(1, 0, scratch, NULL, NULL);
}

long file_syscall(unsigned long call, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                  uint8_t scratch[PROGRAM_MAX])
{
    if (call == SOLIN_SYS_FS_CHECK)
        return store_check() ? (long)store_allocated_blocks() : SOLIN_FILE_IO;
    if (call == SOLIN_SYS_PKG_LIST) {
        if (a1 > SOLIN_PKG_LIST_LIMIT || !user_range(a0, a1 * sizeof(struct solin_pkg_info), true))
            return SOLIN_FILE_INVALID;
        return store_package_list((struct solin_pkg_info *)a0, a1);
    }
    if (call == SOLIN_SYS_PKG_SERVICE_CLOSURE) {
        if (!a2 || a2 > SOLIN_PKG_CLOSURE_LIMIT ||
            !user_range(a1, a2 * sizeof(struct solin_pkg_info), true))
            return SOLIN_FILE_INVALID;
        struct path executable;
        long result = user_path(a0, false, &executable);
        if (result < 0)
            return result;
        return store_package_service_closure(executable.slot, (struct solin_pkg_info *)a1, a2);
    }
    if (call == SOLIN_SYS_PKG_RESTORE_INSTALL)
        return package_restore(a0, a1, a2, a3, scratch);
    if (call == SOLIN_SYS_PKG_INSTALL_BATCH || call == SOLIN_SYS_PKG_TRIAL_INSTALL) {
        if (!service_package_access(NULL))
            return SOLIN_FILE_BUSY;
        bool trial = call == SOLIN_SYS_PKG_TRIAL_INSTALL;
        if (trial && !a3)
            return SOLIN_FILE_INVALID;
        return package_batch(a0, a1, a2, scratch, trial ? a3 : 0, NULL);
    }
    if (call == SOLIN_SYS_PKG_TRIAL_FINISH)
        return package_trial_finish(a0);
    if (call == SOLIN_SYS_PKG_INSTALL || call == SOLIN_SYS_PKG_REMOVE ||
        call == SOLIN_SYS_PKG_REMOVE_CHECKED) {
        if (!service_package_access(NULL))
            return SOLIN_FILE_BUSY;
        return package_mutation(call, a0, a1, a2, scratch);
    }
    struct path path;
    bool follow = call == SOLIN_SYS_FILE_STAT || call == SOLIN_SYS_FILE_STAT_LONG || call == SOLIN_SYS_FILE_READ ||
                  call == SOLIN_SYS_DIR_ENTRY;
    long result = follow ? user_path_follow(a0, false, &path) :
        user_path(a0, call == SOLIN_SYS_MKDIR, &path);
    if (result < 0)
        return result;
    if (call == SOLIN_SYS_SERVICE_ARCHIVE_WRITE)
        return service_archive_write_call(&path, a1, a2, a3);
    if ((call == SOLIN_SYS_FILE_WRITE || call == SOLIN_SYS_MKDIR || call == SOLIN_SYS_TOUCH ||
         call == SOLIN_SYS_REMOVE || call == SOLIN_SYS_RENAME || call == SOLIN_SYS_RENAME_IF) &&
        (kernel_boot_protected(&path) || store_package_protected(&path)))
        return SOLIN_FILE_BUSY;
    if (call == SOLIN_SYS_FILE_WRITE)
        return file_write_call(&path, a1, a2, a3, false);
    if (call == SOLIN_SYS_MKDIR || (call == SOLIN_SYS_TOUCH && path.slot == NO_SLOT))
        return file_create_entry(&path, call == SOLIN_SYS_MKDIR);
    if (path.slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    switch (call) {
    case SOLIN_SYS_RENAME:
        return rename_call(&path, a1, NULL, 0, 0);
    case SOLIN_SYS_RENAME_IF:
        return rename_call(&path, a1, scratch, a2, a3);
    case SOLIN_SYS_FILE_COPY:
        return copy_call(path.slot, a1, scratch);
    case SOLIN_SYS_FILE_READ:
        return file_read_call(path.slot, a1, a2);
    case SOLIN_SYS_DIR_ENTRY:
        return dir_entry_call(path.slot, a1, a2, a3);
    case SOLIN_SYS_FILE_STAT:
    case SOLIN_SYS_FILE_STAT_LONG:
        return file_stat_call(path.slot, a1, a2, call == SOLIN_SYS_FILE_STAT_LONG);
    case SOLIN_SYS_TOUCH:
        if (path.slot == ROOT_SLOT)
            return SOLIN_FILE_ROOT;
        return store_touch(path.slot, wall_seconds()) ? 0 : file_mutation_error();
    case SOLIN_SYS_REMOVE:
        return file_remove_path(&path);
    default:
        return SOLIN_FILE_INVALID;
    }
}
