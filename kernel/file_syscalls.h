#ifndef SOLIN_FILE_SYSCALLS_H
#define SOLIN_FILE_SYSCALLS_H

#include <stdint.h>

long file_syscall(unsigned long call, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3);

#endif
