#ifndef SOLIN_SVC_ARCHIVE_H
#define SOLIN_SVC_ARCHIVE_H

#include "pkg-format.h"
#include "service.h"

#define SVC_DATA_DIR "/var/lib"

/* SOLINSVC v1. All integers are little-endian 32-bit values.
   Header: magic, version, package count, entry count, 32-byte service name.
   Package records: NUL-padded 32-byte name and version, owner first.
   Tree records: kind (0 file, 1 directory), path length including NUL,
   data length, SHA-256 of data, relative path, data. Parents precede children.
   Footer: SHA-256 of the entire preceding archive. */
enum {
    SVC_ARCHIVE_LIMIT = 384 * 1024,
    SVC_ARCHIVE_PACKAGES = SOLIN_PKG_BATCH_LIMIT,
    SVC_ARCHIVE_ENTRIES = 512,
    SVC_ARCHIVE_NAME_OFFSET = 20,
    SVC_ARCHIVE_HEADER = SVC_ARCHIVE_NAME_OFFSET + SOLIN_SERVICE_NAME_SIZE,
    SVC_ARCHIVE_PACKAGE = SOLIN_NAME_MAX + SOLIN_PKG_VERSION_SIZE,
    SVC_ARCHIVE_ENTRY = 12 + PKG_DIGEST_SIZE,
};

struct svc_archive_entry {
    const char *path;
    const unsigned char *data;
    unsigned size;
    bool directory;
};

struct svc_archive {
    char name[SOLIN_SERVICE_NAME_SIZE];
    unsigned package_count, entry_count;
    struct solin_pkg_info packages[SVC_ARCHIVE_PACKAGES];
    struct svc_archive_entry *entries;
};

static inline bool svc_data_root_valid(const char *name)
{
    return svc_name_valid(name) && strcmp(name, "pkg");
}

static inline void svc_data_path(char path[SOLIN_PATH_MAX], const char *name)
{
    memcpy(path, SVC_DATA_DIR "/", sizeof(SVC_DATA_DIR));
    memcpy(path + sizeof(SVC_DATA_DIR), name, strlen(name) + 1);
}

static inline bool svc_archive_path_valid(const char *path, unsigned length, unsigned root_length)
{
    if (!length || length >= SOLIN_PATH_MAX - root_length - 1)
        return false;
    unsigned start = 0;
    for (unsigned end = 0; end <= length; ++end) {
        if (end < length) {
            if (!path[end])
                return false;
            if (path[end] != '/')
                continue;
        }
        unsigned component = end - start;
        if (!component || component >= SOLIN_NAME_MAX ||
            (path[start] == '.' && (component == 1 || (component == 2 && path[start + 1] == '.'))))
            return false;
        start = end + 1;
    }
    return true;
}

static inline bool svc_archive_digest_matches(const unsigned char *bytes, unsigned size,
                                              const unsigned char *expected)
{
    unsigned char digest[PKG_DIGEST_SIZE];
    pkg_sha256(bytes, size, digest);
    return pkg_bytes_equal(digest, expected, sizeof(digest));
}

static inline bool svc_archive_package_valid(const unsigned char *name, const unsigned char *version)
{
    return pkg_zero_padded(name, SOLIN_NAME_MAX) && pkg_name_valid((const char *)name) &&
           pkg_zero_padded(version, SOLIN_PKG_VERSION_SIZE) &&
           pkg_version_valid((const char *)version);
}

static inline bool svc_archive_entry_valid(const struct svc_archive_entry *entries, unsigned index)
{
    const char *path = entries[index].path;
    unsigned parent_length = 0;
    for (unsigned i = 0; path[i]; ++i)
        if (path[i] == '/')
            parent_length = i;
    bool parent_present = !parent_length;
    for (unsigned previous = 0; previous < index; ++previous) {
        const struct svc_archive_entry *old = &entries[previous];
        if (!strcmp(old->path, path))
            return false;
        if (old->directory && strlen(old->path) == parent_length &&
            pkg_bytes_equal(old->path, path, parent_length))
            parent_present = true;
    }
    return parent_present;
}

static inline const char *svc_archive_parse(const unsigned char *image, unsigned size,
                                            struct svc_archive *archive)
{
    if (size < SVC_ARCHIVE_HEADER + PKG_DIGEST_SIZE || size > SVC_ARCHIVE_LIMIT ||
        !pkg_bytes_equal(image, "SOLINSVC", 8) || pkg_read_u32le(image + 8) != 1)
        return "Invalid service backup header or format.\n";
    size -= PKG_DIGEST_SIZE;
    if (!svc_archive_digest_matches(image, size, image + size))
        return "Service backup SHA-256 mismatch.\n";

    const unsigned char *name = image + SVC_ARCHIVE_NAME_OFFSET;
    if (!pkg_zero_padded(name, SOLIN_SERVICE_NAME_SIZE) || !svc_data_root_valid((const char *)name))
        return "Invalid service backup name.\n";
    unsigned root_length = sizeof(SVC_DATA_DIR) + strlen((const char *)name);
    unsigned packages = pkg_read_u32le(image + 12), entries = pkg_read_u32le(image + 16);
    unsigned remaining = size - SVC_ARCHIVE_HEADER;
    if (!packages || packages > SVC_ARCHIVE_PACKAGES || packages > remaining / SVC_ARCHIVE_PACKAGE ||
        entries > SVC_ARCHIVE_ENTRIES)
        return "Invalid service backup package or tree entry count.\n";
    const unsigned char *position = image + SVC_ARCHIVE_HEADER;
    memcpy(archive->name, name, sizeof(archive->name));
    archive->package_count = packages;
    archive->entry_count = entries;
    for (unsigned i = 0; i < packages; ++i) {
        const unsigned char *version = position + SOLIN_NAME_MAX;
        if (!svc_archive_package_valid(position, version))
            return "Invalid service backup package record.\n";
        for (unsigned j = 0; j < i; ++j)
            if (!strcmp(archive->packages[j].name, (const char *)position))
                return "Duplicate service backup package record.\n";
        memcpy(archive->packages[i].name, position, SOLIN_NAME_MAX);
        memcpy(archive->packages[i].version, version, SOLIN_PKG_VERSION_SIZE);
        position += SVC_ARCHIVE_PACKAGE;
        remaining -= SVC_ARCHIVE_PACKAGE;
    }

    if (entries > remaining / (SVC_ARCHIVE_ENTRY + 2))
        return "Truncated service backup tree.\n";
    archive->entries = entries ? user_alloc(entries * sizeof(*archive->entries)) : NULL;
    if (entries && !archive->entries)
        return "Not enough memory to verify the service backup.\n";
    for (unsigned i = 0; i < entries; ++i) {
        if (remaining < SVC_ARCHIVE_ENTRY)
            return "Truncated service backup tree.\n";
        unsigned kind = pkg_read_u32le(position);
        unsigned path_size = pkg_read_u32le(position + 4), bytes = pkg_read_u32le(position + 8);
        const unsigned char *digest = position + 12;
        position += SVC_ARCHIVE_ENTRY;
        remaining -= SVC_ARCHIVE_ENTRY;
        if (kind > 1 || (kind && bytes) || path_size < 2 || path_size > remaining ||
            bytes > remaining - path_size || position[path_size - 1] ||
            !svc_archive_path_valid((const char *)position, path_size - 1, root_length))
            return "Invalid service backup tree record.\n";
        struct svc_archive_entry *entry = &archive->entries[i];
        *entry = (struct svc_archive_entry){(const char *)position, position + path_size, bytes, kind == 1};
        if (!svc_archive_entry_valid(archive->entries, i))
            return "Conflicting or missing service backup tree path.\n";
        if (!svc_archive_digest_matches(entry->data, bytes, digest))
            return "Service backup tree entry SHA-256 mismatch.\n";
        position += path_size + bytes;
        remaining -= path_size + bytes;
    }
    return remaining ? "Unexpected bytes in service backup.\n" : NULL;
}

static inline bool svc_archive_read(const char *path, struct svc_archive *archive)
{
    struct solin_file_info info;
    long result = file_stat(path, &info, SOLIN_FILE_SELF);
    if (result != 1) {
        print_file_error(result < 0 ? result : SOLIN_FILE_MISSING);
        return false;
    }
    if (info.kind != SOLIN_FILE_DATA || !info.size || info.size > SVC_ARCHIVE_LIMIT) {
        write_string(2, "Invalid service backup file type or size.\n");
        return false;
    }
    unsigned char *image = user_alloc(info.size);
    if (!image) {
        write_string(2, "Not enough memory to read the service backup.\n");
        return false;
    }
    result = file_read(path, image, info.size);
    if (result < 0) {
        print_file_error(result);
        return false;
    }
    const char *error = (unsigned long)result == info.size
        ? svc_archive_parse(image, info.size, archive) : "Service backup changed while reading.\n";
    if (error)
        write_string(2, error);
    return !error;
}

#endif
