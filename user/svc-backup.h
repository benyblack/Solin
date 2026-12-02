#ifndef SOLIN_SVC_BACKUP_H
#define SOLIN_SVC_BACKUP_H

#include "service_runtime.h"
#include "svc-archive.h"

struct svc_backup_writer {
    unsigned char *image;
    unsigned position, entries, root_length;
    char path[SOLIN_PATH_MAX];
};

static inline bool svc_backup_error(const char *message)
{
    write_string(2, message);
    return false;
}

static inline bool svc_backup_file_error(long result)
{
    print_file_error(result < 0 ? result : SOLIN_FILE_IO);
    return false;
}

static inline bool svc_backup_tree(struct svc_backup_writer *writer, unsigned directory_length)
{
    const unsigned max_content = SVC_ARCHIVE_LIMIT - PKG_DIGEST_SIZE;
    for (unsigned index = 0;; ++index) {
        struct solin_file_info child;
        long result = file_stat(writer->path, &child, index);
        if (result <= 0)
            return result == 0 || svc_backup_file_error(result);

        unsigned name_size = strlen(child.name) + 1;
        if (name_size + directory_length + 1 > SOLIN_PATH_MAX)
            return svc_backup_error("Service data path exceeds the supported length.\n");
        bool directory = child.kind == SOLIN_FILE_DIRECTORY;
        if (!directory && child.kind != SOLIN_FILE_DATA)
            return svc_backup_error("Service data contains an unsupported file type.\n");
        writer->path[directory_length] = '/';
        memcpy(writer->path + directory_length + 1, child.name, name_size);
        unsigned full_length = directory_length + name_size;
        unsigned path_size = full_length - writer->root_length;
        const char *relative = writer->path + writer->root_length + 1;
        if (!svc_archive_path_valid(relative, path_size - 1, writer->root_length))
            return svc_backup_error("Invalid service data path.\n");

        unsigned data_size = directory ? 0 : child.size;
        unsigned metadata = SVC_ARCHIVE_ENTRY + path_size;
        unsigned remaining = max_content - writer->position;
        if (writer->entries == SVC_ARCHIVE_ENTRIES || metadata > remaining || data_size > remaining - metadata)
            return svc_backup_error("Service data exceeds the backup size or entry limit.\n");
        unsigned char *entry = writer->image + writer->position;
        pkg_write_u32le(entry, directory ? 1 : 0);
        pkg_write_u32le(entry + 4, path_size);
        pkg_write_u32le(entry + 8, data_size);
        memcpy(entry + SVC_ARCHIVE_ENTRY, relative, path_size);
        unsigned char *data = entry + metadata;
        if (!directory) {
            result = file_read(writer->path, data, data_size);
            if (result < 0)
                return svc_backup_file_error(result);
            if ((unsigned long)result != data_size)
                return svc_backup_error("Service data changed while reading.\n");
        }
        pkg_sha256(data, data_size, entry + 12);
        ++writer->entries;
        writer->position += metadata + data_size;
        if (directory && !svc_backup_tree(writer, full_length))
            return false;
        writer->path[directory_length] = '\0';
    }
}

static inline bool svc_backup_write(struct svc_backup_writer *writer, const char *name,
                                    const char *executable, const char *destination)
{
    struct solin_pkg_info packages[SVC_ARCHIVE_PACKAGES];
    long count = package_service_closure(executable, packages, SVC_ARCHIVE_PACKAGES);
    if (count == SOLIN_FILE_MISSING)
        return svc_backup_error("The service executable is not owned by an installed package.\n");
    if (count == SOLIN_FILE_DEPENDENCY)
        return svc_backup_error("The service package dependency versions could not be resolved.\n");
    if (count == SOLIN_FILE_BUFFER_SMALL)
        return svc_backup_error("The service depends on more packages than a backup can include.\n");
    if (count <= 0)
        return svc_backup_file_error(count);

    unsigned char *image = writer->image;
    memcpy(image, "SOLINSVC", 8);
    pkg_write_u32le(image + 8, 1);
    pkg_write_u32le(image + 12, count);
    memset(image + SVC_ARCHIVE_NAME_OFFSET, 0, SOLIN_SERVICE_NAME_SIZE);
    memcpy(image + SVC_ARCHIVE_NAME_OFFSET, name, strlen(name));
    writer->position = SVC_ARCHIVE_HEADER;
    for (long i = 0; i < count; ++i) {
        const struct solin_pkg_info *package = &packages[i];
        unsigned char *entry = image + writer->position;
        memcpy(entry, package->name, SOLIN_NAME_MAX);
        memcpy(entry + SOLIN_NAME_MAX, package->version, SOLIN_PKG_VERSION_SIZE);
        if (!svc_archive_package_valid(entry, entry + SOLIN_NAME_MAX))
            return svc_backup_error("Invalid service package record.\n");
        writer->position += SVC_ARCHIVE_PACKAGE;
    }

    svc_data_path(writer->path, name);
    writer->root_length = strlen(writer->path);
    struct solin_file_info root;
    long result = file_stat(writer->path, &root, SOLIN_FILE_SELF);
    if (result == 1) {
        if (root.kind != SOLIN_FILE_DIRECTORY)
            return svc_backup_error("Service data root is not a directory.\n");
        if (!svc_backup_tree(writer, writer->root_length))
            return false;
    } else if (result != SOLIN_FILE_MISSING && result != SOLIN_FILE_PARENT_MISSING) {
        return svc_backup_file_error(result);
    }
    pkg_write_u32le(image + 16, writer->entries);
    pkg_sha256(image, writer->position, image + writer->position);
    unsigned size = writer->position + PKG_DIGEST_SIZE;
    /* Publish the full image in a single checkpoint, outside the data tree. */
    result = service_archive_write(destination, image, size, writer->path);
    if (result == SOLIN_FILE_ROOT)
        return svc_backup_error("The backup destination is inside the service data tree.\n");
    return result == size || svc_backup_file_error(result);
}

static inline int svc_backup(const char *name, const char *destination)
{
    if (!svc_data_root_valid(name))
        return pkg_format_error("Invalid service data name.\n");
    struct svc_backup_writer writer = {.image = user_alloc(SVC_ARCHIVE_LIMIT)};
    if (!writer.image)
        return pkg_format_error("Not enough memory to build the service backup.\n");
    struct solin_service_result service;
    if (service_call(SVC_BACKUP_QUIESCE, name, &service) < 0)
        return pkg_format_error("Could not pause the supervised service.\n");

    bool saved = svc_backup_write(&writer, name, service.path, destination);
    bool resumed = !service.active || service_call(SVC_START, name, NULL) >= 0;
    bool released = service_call(SVC_RELEASE, name, NULL) >= 0;
    if (!resumed)
        svc_backup_error("Could not resume the supervised service. See svc log.\n");
    if (!released)
        svc_backup_error("Could not release the supervised service.\n");
    if (saved) {
        write_string(1, "Saved service backup for ");
        write_string(1, name);
        write_string(1, ".\n");
    }
    return !(saved && resumed && released);
}

static inline int svc_verify(const char *path)
{
    struct svc_archive archive;
    if (!svc_archive_read(path, &archive))
        return 1;
    if (!(write_string(1, "Verified service backup for ") && write_string(1, archive.name) &&
          write_string(1, ".\n")))
        return 1;
    for (unsigned i = 0; i < archive.package_count; ++i) {
        const struct solin_pkg_info *package = &archive.packages[i];
        if (!(write_string(1, i ? "Requires: " : "Package: ") && write_string(1, package->name) &&
              write_string(1, " ") && write_string(1, package->version) && write_string(1, "\n")))
            return 1;
    }
    return 0;
}

#endif
