#ifndef SOLIN_LINUX_FILES_H
#define SOLIN_LINUX_FILES_H

#include <stdbool.h>
#include <stdint.h>

struct fd_table;
struct path;
struct pty;

struct pty *linux_controlling_pty(void);
void linux_acquire_pty(struct pty *terminal);

long linux_file_result(long result);
/* Resolve a native mutation target, including an unused leaf, while enforcing the proc mount. */
long linux_disk_path(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t address,
                     struct path *path, bool directory_suffix);
long linux_executable_path(unsigned cwd, uintptr_t address, struct path *path);
long linux_executable_name(unsigned cwd, const char *name, struct path *path);
bool linux_store_access(unsigned slot, unsigned mask, bool effective);
long linux_mutation_access(const struct path *path);
long linux_socket_path(unsigned cwd, const char *name, bool bind, unsigned umask);
long linux_files_syscall(struct fd_table *table, unsigned *cwd, unsigned umask, unsigned long call,
                         const uint64_t args[6], bool console_input);
bool linux_files_ready(struct fd_table *table, unsigned long call, int fd, bool console_input);

#endif
