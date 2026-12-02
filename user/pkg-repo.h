#ifndef SOLIN_PKG_REPO_H
#define SOLIN_PKG_REPO_H

#include <string.h>

#include "pkg-format.h"
#include "pkg-index.h"
#include "pkg-local.h"
#include "pkg-trial.h"
#include "stream.h"

#define PKG_REPO_CONFIG "/etc/pkg.repo"

#include "pkg-stage.h"

enum {
    PKG_INDEX_RECORDS = 128,
    PKG_INDEX_URL_LIMIT = 384,
    PKG_REPO_CONFIG_LIMIT = PKG_INDEX_URL_LIMIT + 1 + PKG_DIGEST_HEX_SIZE,
    PKG_PACKAGE_URL_SIZE = PKG_INDEX_URL_LIMIT + PKG_NAME_MAX + PKG_VERSION_MAX +
                           sizeof("//package.spkg"),
    PKG_REPO_UNVISITED = 0,
    PKG_REPO_VISITING,
    PKG_REPO_VERIFIED,
};

struct pkg_repo_record {
    char name[PKG_NAME_MAX + 1];
    char version[PKG_VERSION_MAX + 1];
    char digest[PKG_DIGEST_HEX_SIZE];
    unsigned state;
};

struct pkg_repo_install {
    const char *url;
    unsigned prefix_size;
    const char *stage;
    struct pkg_repo_record *records;
    unsigned count;
    unsigned char *image;
    struct solin_pkg_install *plans;
    unsigned plan_count;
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

/* The last URL component is replaced to construct package requests. */
static char *pkg_repo_url_component(char *url)
{
    unsigned long size = strlen(url);
    unsigned scheme = sizeof("http://") - 1;
    if (size <= scheme || size > PKG_INDEX_URL_LIMIT ||
        !pkg_bytes_equal(url, "http://", scheme) || url[scheme] == '/')
        return NULL;

    char *component = NULL;
    for (unsigned i = scheme; i < size; ++i) {
        unsigned char c = url[i];
        if (c <= ' ' || c >= 127 || c == '#' || c == '?')
            return NULL;
        if (c == '/')
            component = url + i + 1;
    }
    return component == url + size ? NULL : component;
}

static char *pkg_read_repo_config(char config[PKG_REPO_CONFIG_LIMIT + 1], const char **pin)
{
    long size = file_read(PKG_REPO_CONFIG, config, PKG_REPO_CONFIG_LIMIT + 1);
    if (size <= PKG_DIGEST_HEX_SIZE || size > PKG_REPO_CONFIG_LIMIT)
        return NULL;
    if (config[size - 1] == '\n')
        --size;

    unsigned url_size = size - PKG_DIGEST_HEX_SIZE;
    if (url_size > PKG_INDEX_URL_LIMIT || config[url_size] != ' ')
        return NULL;
    config[url_size] = '\0';
    config[size] = '\0';
    *pin = config + url_size + 1;
    if (strlen(config) != url_size || !pkg_repo_hex_valid(*pin))
        return NULL;
    return pkg_repo_url_component(config);
}

static const char *pkg_repo_field(const char *field, const char *end, char *out,
                                  unsigned capacity, char separator)
{
    unsigned size = 0;
    while (field < end && *field != separator) {
        if (!*field || size == capacity - 1)
            return NULL;
        out[size++] = *field++;
    }
    if (field == end || !size)
        return NULL;
    out[size] = '\0';
    return field + 1;
}

static const char *pkg_parse_repo_index(const char *index, unsigned long size,
                                        struct pkg_repo_record *records, unsigned *count)
{
    if (size < sizeof(PKG_INDEX_HEADER) - 1 || size > PKG_INDEX_LIMIT ||
        !pkg_bytes_equal(index, PKG_INDEX_HEADER, sizeof(PKG_INDEX_HEADER) - 1))
        return "pkg: Invalid repository index header.\n";

    const char *names[PKG_INDEX_RECORDS];
    const char *end = index + size;
    const char *line = index + sizeof(PKG_INDEX_HEADER) - 1;
    *count = 0;
    while (line < end) {
        struct pkg_repo_record record = {0};
        const char *version = pkg_repo_field(line, end, record.name, sizeof(record.name), ' ');
        const char *digest = version ? pkg_repo_field(version, end, record.version, sizeof(record.version), ' ') : NULL;
        const char *next = digest ? pkg_repo_field(digest, end, record.digest, sizeof(record.digest), '\n') : NULL;
        if (!next || *count == PKG_INDEX_RECORDS || !pkg_name_valid(record.name) ||
            !pkg_version_valid(record.version) || next - digest != PKG_DIGEST_HEX_SIZE ||
            !pkg_repo_hex_valid(record.digest))
            return "pkg: Invalid repository index entry.\n";

        unsigned name_size = version - line;
        for (unsigned i = 0; i < *count; ++i)
            if (pkg_bytes_equal(names[i], line, name_size))
                return "pkg: Duplicate repository package name.\n";
        names[*count] = line;
        if (records)
            memcpy(&records[*count], &record, sizeof(record));
        ++*count;
        line = next;
    }
    return NULL;
}

static const char *pkg_validate_repo_index(char *index, unsigned long size)
{
    unsigned count;
    return pkg_parse_repo_index(index, size, NULL, &count);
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

#include "pkg-signed.h"

static struct pkg_repo_record *pkg_repo_find(struct pkg_repo_install *install, const char *name)
{
    for (unsigned i = 0; i < install->count; ++i)
        if (!strcmp(install->records[i].name, name))
            return &install->records[i];
    return NULL;
}

static void pkg_repo_package_path(char path[PKG_REPO_STAGE_SIZE], const char *stage, unsigned slot)
{
    memcpy(path, stage, PKG_REPO_STAGE_SIZE);
    path[sizeof("/.pkg-repo-00/") - 1] = pkg_repo_digits[slot / 16];
    path[sizeof("/.pkg-repo-00/0") - 1] = pkg_repo_digits[slot % 16];
    path[sizeof("/.pkg-repo-00/00") - 1] = '\0';
}

static int pkg_repo_prepare(struct pkg_repo_install *install, const struct pkg_repo_record *record,
                            struct solin_pkg_install *plan, const char *path)
{
    char url[PKG_PACKAGE_URL_SIZE];
    unsigned long name_size = strlen(record->name), version_size = strlen(record->version);
    memcpy(url, install->url, install->prefix_size);
    memcpy(url + install->prefix_size, record->name, name_size);
    url[install->prefix_size + name_size] = '/';
    char *version = url + install->prefix_size + name_size + 1;
    memcpy(version, record->version, version_size);
    memcpy(version + version_size, "/package.spkg", sizeof("/package.spkg"));
    if (!pkg_repo_fetch(url, path, PKG_FILE_LIMIT))
        return pkg_repo_error("pkg: Could not fetch the repository package.\n");

    long size = file_read(path, install->image, PKG_FILE_LIMIT + 1);
    if (size < 0)
        return pkg_local_error(size);
    if (size > PKG_FILE_LIMIT)
        return pkg_repo_error("pkg: Repository package exceeds the size limit.\n");
    char digest[PKG_DIGEST_HEX_SIZE];
    pkg_repo_hash(install->image, size, digest);
    if (strcmp(digest, record->digest))
        return pkg_repo_error("pkg: Repository package SHA-256 mismatch.\n");

    struct pkg_package package;
    const char *error = pkg_parse(install->image, size, &package);
    if (error)
        return pkg_repo_error(error);
    if (strcmp(package.name, record->name) || strcmp(package.version, record->version))
        return pkg_repo_error("pkg: Repository package name or version mismatch.\n");
    pkg_prepare_install(plan, &package, path, install->image, size);
    return 0;
}

static int pkg_repo_resolve(struct pkg_repo_install *install, struct pkg_repo_record *record)
{
    if (record->state == PKG_REPO_VISITING)
        return pkg_repo_error("pkg: Repository dependency cycle.\n");
    if (record->state == PKG_REPO_VERIFIED)
        return 0;
    if (install->plan_count == SOLIN_PKG_BATCH_LIMIT)
        return pkg_repo_error("pkg: Repository dependency closure exceeds the package limit.\n");

    unsigned slot = install->plan_count++;
    char path[PKG_REPO_STAGE_SIZE];
    pkg_repo_package_path(path, install->stage, slot);
    struct solin_pkg_install *plan = &install->plans[slot];
    if (pkg_repo_prepare(install, record, plan, path))
        return 1;

    record->state = PKG_REPO_VISITING;
    for (unsigned i = 0; i < plan->dep_count; ++i) {
        struct pkg_repo_record *dependency = pkg_repo_find(install, plan->deps[i].name);
        if (!dependency)
            return pkg_repo_error("pkg: Required package not found in repository.\n");
        if (strcmp(dependency->version, plan->deps[i].version))
            return pkg_repo_error("pkg: Required package version mismatch.\n");
        if (pkg_repo_resolve(install, dependency))
            return 1;
    }
    record->state = PKG_REPO_VERIFIED;
    return 0;
}

static const char *pkg_repo_load(struct pkg_repo_install *install, const char *index,
                                 unsigned long size)
{
    install->records = user_alloc(PKG_INDEX_RECORDS * sizeof(*install->records));
    if (!install->records)
        return "pkg: Not enough memory to read the repository index.\n";
    const char *error = pkg_parse_repo_index(index, size, install->records, &install->count);
    if (error)
        return error;
    install->plans = user_alloc(SOLIN_PKG_BATCH_LIMIT * sizeof(*install->plans));
    install->image = user_alloc(PKG_FILE_LIMIT + 1);
    if (!install->plans || !install->image)
        return "pkg: Not enough memory to resolve repository packages.\n";
    return NULL;
}

static void pkg_repo_remove_plans(const struct pkg_repo_install *install)
{
    for (unsigned i = 0; i < install->plan_count; ++i) {
        char path[PKG_REPO_STAGE_SIZE];
        pkg_repo_package_path(path, install->stage, i);
        file_remove(path);
    }
}

static int pkg_install_from_index(const char *name, const char *url, unsigned prefix_size,
                                  const char *index, unsigned long size, const char *stage,
                                  struct pkg_trial *trial)
{
    struct pkg_repo_install install = {.url = url, .prefix_size = prefix_size, .stage = stage};
    const char *error = pkg_repo_load(&install, index, size);
    if (error)
        return pkg_repo_error(error);
    struct pkg_repo_record *record = pkg_repo_find(&install, name);
    if (!record)
        return pkg_repo_error("pkg: Package not found in repository.\n");

    int result = pkg_repo_resolve(&install, record);
    if (!result)
        result = trial ? pkg_trial_activate(trial, install.plans, install.plan_count) :
                         pkg_install_plan(install.plans, install.plan_count);
    pkg_repo_remove_plans(&install);
    return result;
}

static int pkg_install_from_repo(const char *name, const char *url, unsigned prefix_size,
                                 const char *pin, const char *stage)
{
    if (!pkg_repo_fetch(url, stage, PKG_INDEX_LIMIT))
        return pkg_repo_error("pkg: Could not fetch the repository index.\n");

    unsigned long size;
    char *index = (char *)pkg_read(stage, PKG_INDEX_LIMIT, &size);
    if (!index)
        return 1;
    char digest[PKG_DIGEST_HEX_SIZE];
    pkg_repo_hash(index, size, digest);
    if (strcmp(digest, pin))
        return pkg_repo_error("pkg: Repository index SHA-256 mismatch.\n");
    return pkg_install_from_index(name, url, prefix_size, index, size, stage, NULL);
}

static int pkg_install_named(const char *name, struct pkg_trial *trial)
{
    if (!pkg_name_valid(name))
        return pkg_repo_error("pkg: Invalid package name.\n");
    char config[PKG_REPO_CONFIG_LIMIT + 1];
    const char *pin = NULL;
    char *component, *index;
    unsigned long size;
    int signed_repo = pkg_signed_index(config, &component, &index, &size);
    if (signed_repo < 0)
        return 1;
    if (trial && !signed_repo)
        return pkg_repo_error("pkg: Service trials require a trusted signed repository.\n");
    if (!signed_repo) {
        component = pkg_read_repo_config(config, &pin);
        if (!component)
            return pkg_repo_error("pkg: Expected a repository index URL and SHA-256 in " PKG_REPO_CONFIG ".\n");
    }

    char stage[] = PKG_REPO_STAGE;
    if (!pkg_repo_reserve(stage))
        return 1;
    int result = signed_repo ? pkg_install_from_index(name, config, component - config, index, size, stage, trial) :
                               pkg_install_from_repo(name, config, component - config, pin, stage);
    pkg_repo_release(stage);
    return !result && trial ? pkg_trial_check(trial) : result;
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
