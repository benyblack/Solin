#ifndef SOLIN_KERNEL_WINDOW_H
#define SOLIN_KERNEL_WINDOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void *user_window_backing(size_t bytes);
bool window_display_allowed(uint64_t pid);
void window_process_exit(uint64_t pid);
bool window_ready(uint64_t pid, unsigned long op, unsigned long id);
long window_syscall(unsigned long op, unsigned long id, unsigned long a0, unsigned long a1);

#endif
