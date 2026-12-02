#ifndef SOLIN_LINUX_FILES_H
#define SOLIN_LINUX_FILES_H

#include <stdbool.h>
#include <stdint.h>

struct fd_table;

long linux_file_result(long result);
long linux_files_syscall(struct fd_table *table, unsigned *cwd, unsigned long call,
                         const uint64_t args[6], bool console_input);
bool linux_files_ready(struct fd_table *table, unsigned long call, int fd, bool console_input);

#endif
