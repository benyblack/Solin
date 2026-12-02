#ifndef SOLIN_FILE_SYSCALLS_H
#define SOLIN_FILE_SYSCALLS_H

#include "store.h"
#include <stddef.h>
#include <stdint.h>

const char *process_lookup(const char *name, bool directory_suffix, struct path *path);
const char *process_follow(const char *name, bool directory_suffix, struct path *path);
long user_path(uintptr_t address, bool directory_suffix, struct path *path);
long user_path_follow(uintptr_t address, bool directory_suffix, struct path *path);
long user_directory_path(unsigned cwd, uintptr_t address, size_t capacity);
long file_mutation_error(void);
long file_create_entry(const struct path *path, bool directory);
long file_rename_paths(const struct path *source, const struct path *target);
long file_remove_path(const struct path *path);
long file_syscall(unsigned long call, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                  uint8_t scratch[PROGRAM_MAX]);

#endif
