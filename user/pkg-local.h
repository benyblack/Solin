#ifndef SOLIN_PKG_LOCAL_H
#define SOLIN_PKG_LOCAL_H

#include "pkg-format.h"

static inline int pkg_local_error(long error)
{
    if (error == SOLIN_FILE_EXISTS)
        return pkg_format_error("Package path conflicts with an existing file or reserved command.\n");
    if (error == SOLIN_FILE_MISSING)
        return pkg_format_error("Package is not installed.\n");
    print_file_error(error);
    return 1;
}

static inline int pkg_install_package(const struct pkg_package *package)
{
    struct solin_pkg_info info;
    memcpy(info.name, package->name, sizeof(info.name));
    memcpy(info.version, package->version, sizeof(info.version));
    long result = package_install(&info, package->elf, package->elf_size);
    if (result < 0)
        return pkg_local_error(result);
    return !(write_string(1, "Installed ") && write_string(1, info.name) &&
             write_string(1, " ") && write_string(1, info.version) && write_string(1, ".\n"));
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
    long result = package_remove(&info);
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
