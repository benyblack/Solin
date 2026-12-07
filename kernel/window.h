#ifndef SOLIN_KERNEL_WINDOW_H
#define SOLIN_KERNEL_WINDOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void *user_window_backing(size_t *bytes);
void *user_window_staging(size_t *bytes);
size_t window_memory_reserved(void);
size_t window_staging_capacity(void);
bool window_display_allowed(uint64_t pid);
bool window_manager_owns(uint64_t pid);
void window_process_exit(uint64_t pid);
bool window_ready(uint64_t pid, unsigned long op, unsigned long id);
long window_syscall(unsigned long op, unsigned long id, unsigned long a0, unsigned long a1);
uint32_t user_gpu_session(bool compositor);

#endif
