#include "watchdog.h"
#include <stdint.h>

/* QEMU virt with highmem-ecam=off and i6300esb at bus 0, device 1. */
enum {
    CONFIG = 0x3f008000,
    BAR = 0x10000000,
    PCI_ID = 0x25ab8086,
    PCI_COMMAND = 0x04, PCI_MEM_ENABLE = 2,
    PCI_BAR0 = 0x10,
    WDT_CONFIG = 0x60, WDT_NO_INTERRUPT = 3,
    WDT_CONTROL = 0x68, WDT_ENABLE = 2,
    WDT_RELOAD = 0x0c,
    /* Each stage lasts 5120 * 32768 * 30 ns in QEMU's 1 kHz mode. */
    STAGE_TICKS = 5120,
};
#define MMIO(width, address) (*(volatile uint##width##_t *)(uintptr_t)(address))

static void watchdog_preload(unsigned offset)
{
    MMIO(8, BAR + WDT_RELOAD) = 0x80;
    MMIO(8, BAR + WDT_RELOAD) = 0x86;
    MMIO(32, BAR + offset) = STAGE_TICKS;
}

bool boot_watchdog_arm(void)
{
    if (MMIO(32, CONFIG) != PCI_ID)
        return false;
    MMIO(32, CONFIG + PCI_BAR0) = BAR;
    MMIO(16, CONFIG + PCI_COMMAND) = PCI_MEM_ENABLE;
    MMIO(16, CONFIG + WDT_CONFIG) = WDT_NO_INTERRUPT;
    watchdog_preload(0x00);
    watchdog_preload(0x04);
    MMIO(8, CONFIG + WDT_CONTROL) = WDT_ENABLE;
    return (MMIO(8, CONFIG + WDT_CONTROL) & WDT_ENABLE) != 0;
}

void boot_watchdog_disarm(void)
{
    MMIO(8, CONFIG + WDT_CONTROL) = 0;
}
