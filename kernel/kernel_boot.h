#ifndef SOLIN_KERNEL_BOOT_H
#define SOLIN_KERNEL_BOOT_H

#include <stdint.h>

void kernel_boot_begin(uint64_t magic, uint64_t generation);
void kernel_boot_shell_ready(void);
long kernel_boot_install(unsigned slot);

#endif
