#ifndef SOLIN_KERNEL_BOOT_H
#define SOLIN_KERNEL_BOOT_H

#include "store.h"
#include <stdint.h>

void kernel_boot_begin(uint64_t magic, uint64_t generation);
void kernel_boot_shell_ready(bool prompted);
void kernel_boot_shell_lost(void);
bool kernel_boot_protected(const struct path *path);
long kernel_boot_install(unsigned slot, unsigned tools, uint8_t scratch[PROGRAM_MAX]);

#endif
