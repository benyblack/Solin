#ifndef SOLIN_PKG_LOCAL_H
#define SOLIN_PKG_LOCAL_H

#include "pkg-format.h"

static inline int pkg_local_error(long error)
{
    if (error == SOLIN_FILE_EXISTS)
        return pkg_format_error("Package path conflicts with an existing file or reserved command.\n");
    if (error == SOLIN_FILE_MISSING)
        return pkg_format_error("Package is not installed.\n");
    if (error == SOLIN_FILE_CHANGED)
        return pkg_format_error("Package staging file changed after verification.\n");
    print_file_error(error);
    return 1;
}

static inline void pkg_prepare_install(struct solin_pkg_install *plan,
                                       const struct pkg_package *package,
                                       const char *source, const void *image, unsigned long size)
{
    memset(plan, 0, sizeof(*plan));
    memcpy(plan->info.name, package->name, sizeof(plan->info.name));
    memcpy(plan->info.version, package->version, sizeof(plan->info.version));
    plan->file_count = package->file_count;
    plan->dep_count = package->dep_count;
    memcpy(plan->deps, package->deps, package->dep_count * sizeof(*plan->deps));
    if (source) {
        memcpy(plan->source, source, strlen(source) + 1);
        pkg_sha256(image, size, plan->source_digest);
    }
    for (unsigned i = 0; i < package->file_count; ++i) {
        const struct pkg_file *file = &package->files[i];
        struct solin_pkg_file *entry = &plan->files[i];
        memcpy(entry->path, file->path, strlen(file->path) + 1);
        entry->size = file->size;
        entry->kind = file->executable ? SOLIN_FILE_EXECUTABLE : SOLIN_FILE_DATA;
        if (source)
            entry->offset = file->data - (const unsigned char *)image;
        else
            entry->data = file->data;
    }
}

static inline int pkg_install_plan(const struct solin_pkg_install *plans, unsigned count)
{
    struct solin_pkg_info blocked = {0};
    long result = package_install_batch(plans, count, &blocked);
    if (result == SOLIN_FILE_DEPENDENCY) {
        write_string(2, "Cannot install packages. Dependency check failed for ");
        write_string(2, blocked.name);
        write_string(2, ".\n");
        return 1;
    }
    if (result < 0)
        return pkg_local_error(result);
    for (unsigned i = 0; i < count; ++i) {
        const struct solin_pkg_info *info = &plans[i].info;
        if (!(write_string(1, "Installed ") && write_string(1, info->name) &&
              write_string(1, " ") && write_string(1, info->version) && write_string(1, ".\n")))
            return 1;
    }
    return 0;
}

static inline int pkg_install_package(const struct pkg_package *package)
{
    struct solin_pkg_install plan;
    pkg_prepare_install(&plan, package, NULL, NULL, 0);
    return pkg_install_plan(&plan, 1);
}

static inline int pkg_install_image(const void *image, unsigned long size)
{
    struct pkg_package package;
    const char *error = pkg_parse(image, size, &package);
    return error ? pkg_format_error(error) : pkg_install_package(&package);
}

static inline int pkg_install_local(const char *path)
{
    unsigned long size;
    const void *image = pkg_read(path, PKG_FILE_LIMIT, &size);
    return image ? pkg_install_image(image, size) : 1;
}

static inline int pkg_remove_local(const char *name)
{
    if (!pkg_name_valid(name))
        return pkg_format_error("Invalid package name.\n");
    struct solin_pkg_info info = {0};
    memcpy(info.name, name, strlen(name));
    struct solin_pkg_info blocked = {0};
    long result = package_remove_checked(&info, &blocked);
    if (result == SOLIN_FILE_DEPENDENCY) {
        write_string(2, "Cannot remove ");
        write_string(2, name);
        write_string(2, ". Package is required by ");
        write_string(2, blocked.name);
        write_string(2, ".\n");
        return 1;
    }
    if (result < 0)
        return pkg_local_error(result);
    return !(write_string(1, "Removed ") && write_string(1, name) && write_string(1, ".\n"));
}

static inline int pkg_list_local(void)
{
    struct solin_pkg_info *records = user_alloc(SOLIN_PKG_LIST_LIMIT * sizeof(*records));
    if (!records)
        return pkg_format_error("Not enough memory to list packages.\n");
    long count = package_list(records, SOLIN_PKG_LIST_LIMIT);
    if (count < 0)
        return pkg_local_error(count);
    for (long i = 0; i < count; ++i)
        if (!write_string(1, records[i].name) || !write_string(1, " ") ||
            !write_string(1, records[i].version) || !write_string(1, "\n"))
            return 1;
    return 0;
}

#endif
