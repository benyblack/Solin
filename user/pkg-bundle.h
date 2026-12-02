#ifndef SOLIN_PKG_BUNDLE_H
#define SOLIN_PKG_BUNDLE_H

#include "pkg-format.h"

struct pkg_manifest_row {
    char *kind, *destination, *source;
};

static inline unsigned pkg_manifest_fields(char *line, char **fields)
{
    unsigned count = 0;
    while (*line) {
        while (*line == ' ' || *line == '\t' || *line == '\r')
            ++line;
        if (!*line)
            break;
        if (count == 3)
            return 4;
        fields[count++] = line;
        while (*line && *line != ' ' && *line != '\t' && *line != '\r')
            ++line;
        if (*line)
            *line++ = 0;
    }
    return count;
}

static inline int pkg_build_manifest(const char *manifest_path, const char *output)
{
    unsigned long length;
    char *manifest = (char *)pkg_read(manifest_path, 8192, &length);
    if (!manifest)
        return 1;
    manifest[length] = 0;
    if (strlen(manifest) != length)
        return pkg_format_error("Invalid manifest text.\n");

    char *name = 0, *version = 0;
    struct pkg_manifest_row files[SOLIN_PKG_FILE_LIMIT];
    struct solin_pkg_info deps[SOLIN_PKG_DEP_LIMIT] = {0};
    unsigned nf = 0, nd = 0;
    while (*manifest) {
        char *line = manifest;
        while (*manifest && *manifest != '\n')
            ++manifest;
        if (*manifest)
            *manifest++ = 0;
        char *f[3];
        unsigned count = pkg_manifest_fields(line, f);
        if (!count)
            continue;
        if (count != 3)
            return pkg_format_error("Expected three fields in manifest row.\n");
        if (!name) {
            if (strcmp(f[0], "package") || !pkg_name_valid(f[1]) || !pkg_version_valid(f[2]))
                return pkg_format_error("Expected package NAME VERSION at the beginning of the manifest.\n");
            name = f[1];
            version = f[2];
        } else if (!strcmp(f[0], "requires")) {
            if (nd == SOLIN_PKG_DEP_LIMIT || !pkg_name_valid(f[1]) || !pkg_version_valid(f[2]))
                return pkg_format_error("Invalid manifest dependency.\n");
            memcpy(deps[nd].name, f[1], strlen(f[1]));
            memcpy(deps[nd].version, f[2], strlen(f[2]));
            ++nd;
        } else if (!strcmp(f[0], "exec") || !strcmp(f[0], "data")) {
            if (nf == SOLIN_PKG_FILE_LIMIT || !solin_pkg_path_valid(f[1], !strcmp(f[0], "exec")))
                return pkg_format_error("Invalid manifest file count or destination.\n");
            files[nf++] = (struct pkg_manifest_row){f[0], f[1], f[2]};
        } else {
            return pkg_format_error("Unknown manifest directive.\n");
        }
    }
    if (!nf)
        return pkg_format_error("A package needs at least one file.\n");

    unsigned char *image = user_alloc(PKG_FILE_LIMIT);
    if (!image)
        return pkg_format_error("Not enough memory to build package.\n");
    memset(image, 0, PKG_HEADER_SIZE);
    memcpy(image, "SOLINPKG", 8);
    pkg_write_u32le(image + 8, 2);
    memcpy(image + PKG_NAME_OFFSET, name, strlen(name));
    memcpy(image + PKG_VERSION_OFFSET, version, strlen(version));
    unsigned char *payload = image + PKG_HEADER_SIZE;
    pkg_write_u32le(payload, nf);
    pkg_write_u32le(payload + 4, nd);
    unsigned used = PKG_HEADER_SIZE + 8;
    for (unsigned i = 0; i < nd; ++i) {
        memcpy(image + used, deps[i].name, 32);
        memcpy(image + used + 32, deps[i].version, 32);
        used += 64;
    }
    for (unsigned i = 0; i < nf; ++i) {
        struct pkg_manifest_row *row = &files[i];
        unsigned path_size = strlen(row->destination) + 1;
        struct solin_file_info info;
        long status = file_stat(row->source, &info, SOLIN_FILE_SELF);
        if (status < 0) {
            print_file_error(status);
            return 1;
        }
        if (info.kind == SOLIN_FILE_DIRECTORY)
            return pkg_format_error("A manifest source is a directory.\n");
        unsigned head_size = 12 + path_size;
        if (head_size > PKG_FILE_LIMIT - used || info.size > PKG_FILE_LIMIT - used - head_size)
            return pkg_format_error("Package contents exceed the size limit.\n");
        pkg_write_u32le(image + used, !strcmp(row->kind, "exec"));
        pkg_write_u32le(image + used + 4, path_size);
        pkg_write_u32le(image + used + 8, info.size);
        memcpy(image + used + 12, row->destination, path_size);
        used += head_size;
        long read = file_read(row->source, image + used, info.size);
        if (read < 0 || (unsigned long)read != info.size)
            return pkg_format_error("Could not read the complete manifest source.\n");
        used += info.size;
    }
    unsigned body_size = used - PKG_HEADER_SIZE;
    pkg_write_u32le(image + 12, body_size);
    pkg_sha256_parts(image, PKG_DIGEST_OFFSET, payload, body_size, image + PKG_DIGEST_OFFSET);
    struct pkg_package check;
    const char *error = pkg_parse(image, used, &check);
    if (error)
        return pkg_format_error(error);
    long written = file_write(output, image, used, 0);
    if (written < 0) {
        print_file_error(written);
        return 1;
    }
    return (unsigned long)written != used;
}
#endif
