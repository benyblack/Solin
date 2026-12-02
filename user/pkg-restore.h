#ifndef SOLIN_PKG_RESTORE_H
#define SOLIN_PKG_RESTORE_H

#include "ipv4_text.h"
#include "pkg-repo.h"
#include "service.h"
#include "svc-archive.h"

/* Restore keeps the parsed backup live while it verifies the package closure.
   The seven allocations can need up to six 15-byte alignment gaps. */
_Static_assert(SVC_ARCHIVE_LIMIT + SVC_ARCHIVE_ENTRIES * sizeof(struct svc_archive_entry) +
               2 * PKG_SIGNED_LIMIT + PKG_SIGNED_SIGNATURE_BYTES +
               PKG_INDEX_RECORDS * sizeof(struct pkg_repo_record) +
               SOLIN_PKG_BATCH_LIMIT * sizeof(struct solin_pkg_install) + PKG_FILE_LIMIT + 1 +
               6 * 15 <= SOLIN_HEAP_SIZE, "service restore must fit in the process heap");

static int pkg_restore_index(struct pkg_repo_install *install, const struct svc_archive *archive)
{
    struct pkg_repo_record exact[SOLIN_PKG_BATCH_LIMIT];
    for (unsigned i = 0; i < archive->package_count; ++i) {
        const struct solin_pkg_info *package = &archive->packages[i];
        const struct pkg_repo_record *record = pkg_repo_find(install, package->name);
        if (!record || strcmp(record->version, package->version))
            return pkg_repo_error("svc: A recorded package version is absent from the trusted signed index.\n");
        exact[i] = *record;
    }

    /* Resolve only within the recorded versions, then prove they are all required. */
    struct pkg_repo_install restricted = *install;
    restricted.records = exact;
    restricted.count = archive->package_count;
    int result = pkg_repo_resolve(&restricted, &exact[0]);
    install->plan_count = restricted.plan_count;
    if (result)
        return 1;
    if (install->plan_count != archive->package_count)
        return pkg_repo_error("svc: Backup packages do not match the signed dependency closure.\n");
    return 0;
}

static bool pkg_restore_definition(struct pkg_repo_install *install, const char *service,
                                   struct svc_definition *definition)
{
    const struct solin_pkg_install *root = &install->plans[0];
    long length = file_read(root->source, install->image, PKG_FILE_LIMIT + 1);
    if (length < 0 || length > PKG_FILE_LIMIT)
        return false;
    unsigned char digest[PKG_DIGEST_SIZE];
    pkg_sha256(install->image, length, digest);
    if (!pkg_bytes_equal(digest, root->source_digest, sizeof(digest)))
        return false;

    char path[SOLIN_PATH_MAX];
    svc_definition_path(path, service);
    for (unsigned i = 0; i < root->file_count; ++i) {
        const struct solin_pkg_file *file = &root->files[i];
        if (strcmp(file->path, path) || file->kind != SOLIN_FILE_DATA ||
            file->size >= sizeof(definition->text))
            continue;
        memcpy(definition->text, install->image + file->offset, file->size);
        if (!svc_parse_definition(definition, file->size) || !definition->health_port)
            return false;
        for (unsigned j = 0; j < root->file_count; ++j)
            if (root->files[j].kind == SOLIN_FILE_EXECUTABLE &&
                !strcmp(root->files[j].path, definition->argv[0]))
                return true;
    }
    return false;
}

static bool pkg_restore_url(const struct svc_definition *definition, char *url)
{
    struct solin_ipv4_config config;
    if (solin_ipv4_status(&config) != 0 || !config.configured || !config.address)
        return false;
    char address[16];
    char *end = address + sizeof(address) - 1;
    const char *host = format_ipv4(end, config.address);
    static const char scheme[] = "http://";
    memcpy(url, scheme, sizeof(scheme) - 1);
    url += sizeof(scheme) - 1;
    memcpy(url, host, end - host);
    url += end - host;
    *url++ = ':';
    unsigned length = strlen(definition->health_port);
    memcpy(url, definition->health_port, length);
    memcpy(url + length, definition->health_path, strlen(definition->health_path) + 1);
    return true;
}

static long pkg_restore_ensure_dir(const char *path)
{
    struct solin_file_info info;
    long result = file_stat(path, &info, SOLIN_FILE_SELF);
    if (result == SOLIN_FILE_MISSING) {
        result = file_mkdir(path);
        if (result != SOLIN_FILE_EXISTS && result != SOLIN_FILE_BUSY)
            return result;
        result = file_stat(path, &info, SOLIN_FILE_SELF);
    }
    if (result < 0)
        return result;
    return result == 1 && info.kind == SOLIN_FILE_DIRECTORY ? 0 : SOLIN_FILE_NOT_DIRECTORY;
}

static long pkg_restore_reserve(char path[SOLIN_PATH_MAX])
{
    long result = pkg_restore_ensure_dir("/var");
    if (result == 0)
        result = pkg_restore_ensure_dir("/var/lib");
    if (result < 0)
        return result;
    static const char base[] = "/var/lib/.restore-00";
    memcpy(path, base, sizeof(base));
    result = SOLIN_FILE_EXISTS;
    for (unsigned i = 0; i < 256 && result == SOLIN_FILE_EXISTS; ++i) {
        path[sizeof(base) - 3] = pkg_repo_digits[i / 16];
        path[sizeof(base) - 2] = pkg_repo_digits[i % 16];
        result = file_mkdir(path);
    }
    return result;
}

static long pkg_restore_stage(const struct svc_archive *archive, const char *stage)
{
    long result = chdir(stage);
    if (result < 0)
        return result;
    /* Use relative paths, so the private staging name does not reduce the
       maximum path length supported by the backup's service data directory. */
    for (unsigned i = 0; i < archive->entry_count; ++i) {
        const struct svc_archive_entry *entry = &archive->entries[i];
        result = entry->directory ? file_mkdir(entry->path) :
                 file_write(entry->path, entry->data, entry->size, 0);
        if (result >= 0 && result != (entry->directory ? 0 : (long)entry->size))
            result = SOLIN_FILE_IO;
        if (result < 0)
            break;
    }
    long leave = chdir("/");
    return result < 0 ? result : leave;
}

static void pkg_restore_remove_stage(const struct svc_archive *archive, const char *stage)
{
    if (chdir(stage) < 0)
        return;
    for (unsigned i = archive->entry_count; i; --i)
        file_remove(archive->entries[i - 1].path);
    chdir("/");
    file_remove(stage);
}

static int pkg_restore_release(const char *service, bool was_active)
{
    int result = 0;
    if (was_active && service_call(SVC_START, service, NULL) < 0)
        result = pkg_repo_error("svc: Could not restart the previous service.\n");
    if (service_call(SVC_RELEASE, service, NULL) < 0)
        result = pkg_repo_error("svc: Could not release the service restore lease.\n");
    return result;
}

static int pkg_restore_activate(const struct pkg_repo_install *install,
                                const struct solin_restore_spec *spec, const struct pkg_trial *probe,
                                bool *consumed)
{
    struct solin_service_result previous;
    if (service_call(SVC_RESTORE_QUIESCE, spec->service, &previous) < 0)
        return pkg_repo_error("svc: Could not acquire the service for restore.\n");

    struct solin_pkg_info blocked = {0};
    long result = package_restore_install(install->plans, install->plan_count, &blocked, spec);
    if (result < 0) {
        pkg_restore_release(spec->service, previous.active);
        if (result == SOLIN_FILE_DEPENDENCY) {
            write_string(2, "svc: Restore conflicts with installed package ");
            write_string(2, blocked.name);
            return pkg_repo_error(".\n");
        }
        return pkg_local_error(result);
    }
    *consumed = true;

    if (pkg_trial_pid(probe, SVC_START)) {
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            unsigned long pid = pkg_trial_pid(probe, SVC_STATUS);
            if (pid && pkg_trial_probe(probe, pid) && pid == pkg_trial_pid(probe, SVC_STATUS)) {
                if (package_trial_finish(true) == 0) {
                    int release = pkg_restore_release(spec->service, false);
                    return !write_string(1, "svc: Service restored and enabled.\n") || release;
                }
                break;
            }
        }
    }
    if (service_call(SVC_RESTORE_QUIESCE, spec->service, NULL) < 0 ||
        package_trial_finish(false) < 0)
        return pkg_repo_error("svc: Could not roll back the restore. Reboot to retry recovery.\n");
    pkg_restore_release(spec->service, previous.active);
    return pkg_repo_error("svc: Service restore rolled back.\n");
}

static int pkg_restore_from_index(struct pkg_repo_install *install, const struct svc_archive *archive)
{
    if (pkg_restore_index(install, archive))
        return 1;

    struct svc_definition definition;
    if (!pkg_restore_definition(install, archive->name, &definition))
        return pkg_repo_error("svc: The signed service package must own its definition and executable "
                              "and specify an HTTP health check.\n");
    char url[sizeof("http://255.255.255.255:65535") + SOLIN_PATH_MAX];
    if (!pkg_restore_url(&definition, url))
        return pkg_repo_error("svc: Configure local IPv4 before restoring the service.\n");

    struct solin_restore_spec spec = {0};
    struct pkg_trial probe = {
        .service = spec.service, .url = url, .expected = definition.health_expected,
    };
    memcpy(spec.service, archive->name, strlen(archive->name) + 1);
    memcpy(spec.executable, definition.argv[0], strlen(definition.argv[0]) + 1);
    memcpy(probe.executable, spec.executable, strlen(spec.executable) + 1);

    long status = pkg_restore_reserve(spec.stage);
    if (status < 0)
        return pkg_local_error(status);
    status = pkg_restore_stage(archive, spec.stage);
    bool consumed = false;
    int result = status < 0 ? pkg_local_error(status) : pkg_restore_activate(install, &spec, &probe, &consumed);
    if (!consumed)
        pkg_restore_remove_stage(archive, spec.stage);
    return result;
}

static int pkg_restore(const char *service, const char *path)
{
    if (!svc_data_root_valid(service))
        return pkg_repo_error("svc: Invalid service name for restore.\n");
    struct svc_archive archive;
    if (!svc_archive_read(path, &archive))
        return pkg_repo_error("svc: Invalid or corrupt service backup.\n");
    if (strcmp(archive.name, service))
        return pkg_repo_error("svc: Backup belongs to a different service.\n");
    if (!archive.package_count || archive.package_count > SOLIN_PKG_BATCH_LIMIT)
        return pkg_repo_error("svc: Backup exceeds the package transaction limit.\n");

    char config[PKG_INDEX_URL_LIMIT + 1], *component, *index;
    unsigned long size;
    int trusted = pkg_signed_index(config, &component, &index, &size);
    if (trusted < 0)
        return 1;
    if (!trusted)
        return pkg_repo_error("svc: Restore requires a trusted signed repository.\n");
    char stage[] = PKG_REPO_STAGE;
    struct pkg_repo_install install = {.url = config, .prefix_size = component - config, .stage = stage};
    const char *error = pkg_repo_load(&install, index, size);
    if (error)
        return pkg_repo_error(error);
    if (!pkg_repo_reserve(stage))
        return 1;
    int result = pkg_restore_from_index(&install, &archive);
    pkg_repo_remove_plans(&install);
    pkg_repo_release(stage);
    return result;
}

#endif
