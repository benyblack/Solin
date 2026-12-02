#ifndef SOLIN_BOOT_WATCHDOG_H
#define SOLIN_BOOT_WATCHDOG_H

#include <stdbool.h>

bool boot_watchdog_arm(void);
void boot_watchdog_disarm(void);

#endif
