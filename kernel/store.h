#ifndef SOLIN_STORE_H
#define SOLIN_STORE_H

#include <stdbool.h>
#include <stdint.h>
#include "user_abi.h"

enum { NAME_SIZE = SOLIN_COMPONENT_MAX, LINE_SIZE = 192, FILE_COUNT = 2048,
       PROGRAM_MAX = 512 * 1024, FILE_MAX = 8 * 1024 * 1024,
       SNAPSHOT_BYTES = 64 * 1024, DISK_BYTES = 128 * 1024 * 1024 };
enum { ROOT_SLOT = FILE_COUNT, NO_SLOT };
enum { STORE_DEFAULT_MODE = 0x1000 };
#define STORE_NAME_TOO_LONG "Path component is too long."
#define STORE_SEARCH_DENIED "Directory search permission denied."
struct path { unsigned parent, slot; char name[NAME_SIZE]; bool directory_alias; };
struct file { char name[NAME_SIZE], text[LINE_SIZE]; };
struct store_metadata {
    int64_t modified;
    uint32_t nanoseconds, uid, gid;
    unsigned mode;
    bool symlink;
};
struct solin_pkg_info;
struct solin_pkg_install;
struct solin_restore_spec;

bool store_load(void);
const struct file *store_files(void);
const char *store_lookup(const char *name, bool allow_directory_suffix, struct path *path);
const char *store_lookup_at(unsigned directory, const char *name, bool allow_directory_suffix,
                            struct path *path);
const char *store_walk_at(unsigned directory, const char *name, bool allow_directory_suffix,
                          bool follow, struct path *path, const char **suffix);
const char *store_walk_at_checked(unsigned directory, const char *name, bool allow_directory_suffix,
                                  bool follow, struct path *path, const char **suffix,
                                  bool (*search)(unsigned, bool), bool effective);
const char *store_follow_at(unsigned directory, const char *name, bool allow_directory_suffix,
                            struct path *path);
unsigned store_parent(unsigned slot);
bool store_directory(unsigned slot);
uint32_t store_modified(unsigned slot);
struct store_metadata store_metadata(unsigned slot);
unsigned store_permissions(unsigned slot, struct store_metadata metadata);
bool store_symlink(unsigned slot);
bool store_socket(unsigned slot);
bool store_explicit_mode(unsigned slot);
int store_readlink(unsigned slot, char *target, unsigned capacity);
bool store_create_symlink(const struct path *path, const char *target, uint32_t now,
                          uint32_t uid, uint32_t gid);
bool store_create_directory(const struct path *path, unsigned mode, uint32_t now,
                            uint32_t uid, uint32_t gid);
unsigned store_create_socket(const struct path *path, unsigned mode, uint32_t now,
                             uint32_t uid, uint32_t gid);
bool store_set_metadata(unsigned slot, const struct store_metadata *metadata);
bool store_full(void);
bool store_out_of_space(void);
bool store_has_children(unsigned slot);
bool store_put(const struct path *path, const char *text, bool directory, uint32_t now);
bool store_touch(unsigned slot, uint32_t now);
bool store_remove(unsigned slot);
bool store_rename(const struct path *source, const struct path *destination);
bool store_replace_file(const struct path *source, const struct path *destination);
/* Move named live entries to saved and restore their replacements in one checkpoint. */
bool store_exchange_children(unsigned live, unsigned saved, unsigned next, unsigned marker,
                             char selection, const char *const names[], unsigned count);
bool store_check(void);
unsigned store_allocated_blocks(void);
unsigned store_program_size(unsigned slot);
bool store_executable(unsigned slot);
bool store_read_program(unsigned slot, uint8_t buffer[PROGRAM_MAX]);

unsigned store_file_size(unsigned slot);
int store_read_file(unsigned slot, void *buffer, unsigned capacity);
int store_read_file_range(unsigned slot, void *buffer, unsigned offset, unsigned count);
bool store_file_sha256(unsigned slot, unsigned char digest[32]);
bool store_write_file(const struct path *path, const void *buffer, unsigned size,
                      bool executable, uint32_t now);
bool store_open_file(const struct path *path, unsigned mode, uint32_t now,
                     uint32_t uid, uint32_t gid);
/* Publish data atomically while existing readers retain the previous file. */
bool store_publish_data(const struct path *path, const void *buffer, unsigned size, uint32_t now);
/* Publish a regular file in one checkpoint and return its FNV-1a checksum. */
bool store_copy_file(unsigned source, const struct path *destination, uint32_t now,
                     bool executable, uint32_t *checksum);

/* Scratch space for a single-checkpoint, no-replace copy of a file or directory. */
struct store_copy_work {
    unsigned original[FILE_COUNT], parent[FILE_COUNT], created[FILE_COUNT];
};
bool store_duplicate_tree(unsigned source, const struct path *target, struct store_copy_work *work);

/* Installed package files and their records share one checkpoint. */
void store_freeze_service(const char *name);
bool store_service_data_frozen(unsigned slot);
bool store_package_protected(const struct path *path);
unsigned store_package_directory(const char *name);
long store_package_install(const struct solin_pkg_install *plans, const unsigned sources[],
                           unsigned count, uint32_t now, struct solin_pkg_info *blocked);
long store_package_trial_install(const struct solin_pkg_install *plans, const unsigned sources[],
                                 unsigned count, uint32_t now, struct solin_pkg_info *blocked,
                                 const char *executable);
long store_package_restore(const struct solin_pkg_install *plans, const unsigned sources[],
                           unsigned count, uint32_t now, struct solin_pkg_info *blocked,
                           const struct solin_restore_spec *spec);
long store_package_trial_finish(bool confirm);
bool store_package_trial_pending(void);
bool store_package_trial_hidden(unsigned slot);
bool store_package_trial_recover(void);
bool store_package_trial_blocks_program(unsigned slot);
bool store_package_uses_executable(const char *name, bool (*running)(unsigned));
long store_package_remove(const char *name, struct solin_pkg_info *blocked);
long store_package_list(struct solin_pkg_info *records, unsigned capacity);
long store_package_service_closure(unsigned executable, struct solin_pkg_info *records,
                                   unsigned capacity);

/* A held regular file keeps its slot reserved after unlink. */
bool store_stream_hold(unsigned slot);
/* Directory descriptors also retain their inode slot until the last close. */
bool store_directory_hold(unsigned slot);
void store_stream_drop(unsigned slot);
unsigned store_stream_size(unsigned slot);
int store_stream_read(unsigned slot, void *buffer, unsigned offset, unsigned count);
bool store_stream_write(unsigned slot, const void *buffer, unsigned offset, unsigned count,
                        uint32_t now);
bool store_stream_truncate(unsigned slot, unsigned size, uint32_t now);
bool store_sync(void);

#ifdef SOLIN_IMAGE_TOOL
bool store_import_legacy(const uint8_t *old_disk, unsigned size);
unsigned store_system_release(void);
bool store_set_system_release(unsigned release);
#endif
#endif
