#ifndef SOLIN_PKG_REPO_H
#define SOLIN_PKG_REPO_H

#include <string.h>

#include "pkg-format.h"
#include "pkg-local.h"
#include "stream.h"

#define PKG_REPO_CONFIG "/etc/pkg.repo"
#define PKG_INDEX_HEADER "SOLIN-PKG-INDEX 1\n"

enum {
    PKG_INDEX_LIMIT = 16384,
    PKG_INDEX_RECORDS = 128,
    PKG_INDEX_URL_LIMIT = 384,
    PKG_REPO_CONFIG_LIMIT = PKG_INDEX_URL_LIMIT + 1 + PKG_DIGEST_HEX_SIZE,
    PKG_PACKAGE_URL_SIZE = PKG_INDEX_URL_LIMIT + PKG_NAME_MAX + PKG_VERSION_MAX +
                           sizeof("//package.spkg"),
};

struct pkg_repo_record {
    char *version;
    const char *digest;
};

static int pkg_repo_error(const char *message)
{
    write_string(2, message);
    return 1;
}

static bool pkg_repo_hex_valid(const char *hex)
{
    for (unsigned i = 0; i < PKG_DIGEST_HEX_SIZE - 1; ++i) {
        char c = hex[i];
        if ((c < '0' || c > '9') && (c < 'a' || c > 'f'))
            return false;
    }
    return !hex[PKG_DIGEST_HEX_SIZE - 1];
}

static void pkg_repo_hash(const void *image, unsigned long size, char hex[PKG_DIGEST_HEX_SIZE])
{
    unsigned char digest[PKG_DIGEST_SIZE];
    pkg_sha256(image, size, digest);
    pkg_digest_hex(digest, hex);
}

/* Return the beginning of the last URL component, to be replaced for package requests. */
static char *pkg_read_repo_config(char config[PKG_REPO_CONFIG_LIMIT + 1], const char **pin)
{
    long size = file_read(PKG_REPO_CONFIG, config, PKG_REPO_CONFIG_LIMIT);
    if (size <= PKG_DIGEST_HEX_SIZE)
        return NULL;
    if (config[size - 1] == '\n')
        --size;

    unsigned url_size = size - PKG_DIGEST_HEX_SIZE;
    if (url_size <= sizeof("http://") - 1 || url_size > PKG_INDEX_URL_LIMIT ||
        config[url_size] != ' ' || !pkg_bytes_equal(config, "http://", sizeof("http://") - 1))
        return NULL;

    char *component = NULL;
    for (unsigned i = sizeof("http://") - 1; i < url_size; ++i) {
        unsigned char c = config[i];
        if (c <= ' ' || c >= 127 || c == '#' || c == '?')
            return NULL;
        if (c == '/')
            component = config + i + 1;
    }
    if (config[sizeof("http://") - 1] == '/' || !component || component == config + url_size)
        return NULL;

    config[url_size] = '\0';
    config[size] = '\0';
    *pin = config + url_size + 1;
    return pkg_repo_hex_valid(*pin) ? component : NULL;
}

static char *pkg_repo_next_field(char *field)
{
    while (*field && *field != ' ')
        ++field;
    if (!*field)
        return NULL;
    *field = '\0';
    return field + 1;
}

static const char *pkg_parse_repo_index(char *index, unsigned long size, const char *name,
                                        struct pkg_repo_record *record)
{
    if (size < sizeof(PKG_INDEX_HEADER) - 1 ||
        !pkg_bytes_equal(index, PKG_INDEX_HEADER, sizeof(PKG_INDEX_HEADER) - 1))
        return "pkg: Invalid repository index header.\n";

    char *names[PKG_INDEX_RECORDS];
    unsigned count = 0;
    char *end = index + size;
    char *line = index + sizeof(PKG_INDEX_HEADER) - 1;
    while (line < end) {
        char *newline = line;
        while (newline < end && *newline && *newline != '\n')
            ++newline;
        if (newline == end || *newline != '\n' || count == PKG_INDEX_RECORDS)
            return "pkg: Invalid repository index entry.\n";
        *newline = '\0';

        char *version = pkg_repo_next_field(line);
        if (!version)
            return "pkg: Invalid repository index entry.\n";
        char *digest = pkg_repo_next_field(version);
        if (!digest)
            return "pkg: Invalid repository index entry.\n";
        if (!pkg_name_valid(line) || !pkg_version_valid(version) ||
            newline - digest != PKG_DIGEST_HEX_SIZE - 1 || !pkg_repo_hex_valid(digest))
            return "pkg: Invalid repository index entry.\n";

        for (unsigned i = 0; i < count; ++i)
            if (!strcmp(names[i], line))
                return "pkg: Duplicate repository package name.\n";
        names[count++] = line;
        if (!strcmp(name, line)) {
            record->version = version;
            record->digest = digest;
        }
        line = newline + 1;
    }
    return record->version ? NULL : "pkg: Package not found in repository.\n";
}

static bool pkg_repo_fetch(const char *url, const char *output, unsigned long limit)
{
    char bytes[16];
    bytes[sizeof(bytes) - 1] = '\0';
    const char *argv[] = {"fetch", "--max-size", format_unsigned(bytes + sizeof(bytes) - 1, limit),
                          url, output};
    struct solin_spawn_options options = {0, 1, 2, SOLIN_SPAWN_SAME_GROUP, 0};
    long pid = process_spawn("/bin/fetch", sizeof(argv) / sizeof(argv[0]), argv, &options);
    int status;
    return pid > 0 && process_wait(pid, &status, 0) == pid && status == 0;
}

static int pkg_install_from_repo(const char *name, const char *index_url, unsigned prefix_size,
                                 const char *pin, const char *staging_file)
{
    if (!pkg_repo_fetch(index_url, staging_file, PKG_INDEX_LIMIT))
        return pkg_repo_error("pkg: Could not fetch the repository index.\n");

    unsigned long size;
    char *index = (char *)pkg_read(staging_file, PKG_INDEX_LIMIT, &size);
    if (!index)
        return 1;
    char digest[PKG_DIGEST_HEX_SIZE];
    pkg_repo_hash(index, size, digest);
    if (strcmp(digest, pin))
        return pkg_repo_error("pkg: Repository index SHA-256 mismatch.\n");

    struct pkg_repo_record record = {0};
    const char *error = pkg_parse_repo_index(index, size, name, &record);
    if (error)
        return pkg_repo_error(error);

    char url[PKG_PACKAGE_URL_SIZE];
    unsigned long name_size = strlen(name), version_size = strlen(record.version);
    memcpy(url, index_url, prefix_size);
    memcpy(url + prefix_size, name, name_size);
    url[prefix_size + name_size] = '/';
    char *version = url + prefix_size + name_size + 1;
    memcpy(version, record.version, version_size);
    memcpy(version + version_size, "/package.spkg", sizeof("/package.spkg"));
    if (!pkg_repo_fetch(url, staging_file, PKG_FILE_LIMIT))
        return pkg_repo_error("pkg: Could not fetch the repository package.\n");

    void *image = pkg_read(staging_file, PKG_FILE_LIMIT, &size);
    if (!image)
        return 1;
    pkg_repo_hash(image, size, digest);
    if (strcmp(digest, record.digest))
        return pkg_repo_error("pkg: Repository package SHA-256 mismatch.\n");

    struct pkg_package package;
    error = pkg_parse(image, size, &package);
    if (error)
        return pkg_repo_error(error);
    if (strcmp(package.name, name) || strcmp(package.version, record.version))
        return pkg_repo_error("pkg: Repository package name or version mismatch.\n");
    return pkg_install_package(&package);
}

static int pkg_install_named(const char *name)
{
    if (!pkg_name_valid(name))
        return pkg_repo_error("pkg: Invalid package name.\n");
    char config[PKG_REPO_CONFIG_LIMIT + 1];
    const char *pin;
    char *component = pkg_read_repo_config(config, &pin);
    if (!component)
        return pkg_repo_error("pkg: Expected a repository index URL and SHA-256 in " PKG_REPO_CONFIG ".\n");

    static const char digits[] = "0123456789abcdef";
    char stage[] = "/.pkg-repo-00/download";
    char *tag = stage + sizeof("/.pkg-repo-") - 1;
    char *slash = tag + 2;
    /* Reserve the directory atomically so concurrent downloads use distinct files. */
    *slash = '\0';
    long reserved = SOLIN_FILE_EXISTS;
    for (unsigned i = 0; i < 256 && reserved == SOLIN_FILE_EXISTS; ++i) {
        tag[0] = digits[i / 16];
        tag[1] = digits[i % 16];
        reserved = file_mkdir(stage);
    }
    if (reserved < 0) {
        print_file_error(reserved);
        return pkg_repo_error("pkg: Could not reserve a repository staging directory.\n");
    }

    *slash = '/';
    int result = pkg_install_from_repo(name, config, component - config, pin, stage);
    file_remove(stage);
    *slash = '\0';
    file_remove(stage);
    return result;
}

static int pkg_repo_digest(const char *path)
{
    unsigned long size;
    void *image = pkg_read(path, PKG_FILE_LIMIT, &size);
    if (!image)
        return 1;
    char digest[PKG_DIGEST_HEX_SIZE];
    pkg_repo_hash(image, size, digest);
    return !(write_string(1, digest) && write_string(1, "\n"));
}

static int pkg_repo_entry(const char *path)
{
    unsigned long size;
    void *image = pkg_read(path, PKG_FILE_LIMIT, &size);
    if (!image)
        return 1;
    struct pkg_package package;
    const char *error = pkg_parse(image, size, &package);
    if (error)
        return pkg_repo_error(error);
    char digest[PKG_DIGEST_HEX_SIZE];
    pkg_repo_hash(image, size, digest);
    return !(write_string(1, package.name) && write_string(1, " ") &&
             write_string(1, package.version) && write_string(1, " ") &&
             write_string(1, digest) && write_string(1, "\n"));
}

#endif
