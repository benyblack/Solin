#include "solin.h"
#include "store.h"
#include "user_abi.h"

/* Hardware addresses for the single-core QEMU virt machine with GICv2. */
#define REG32(address) (*(volatile unsigned int *)(address))
#define UART 0x09000000UL
#define GIC_DIST 0x08000000UL
#define GIC_CPU 0x08010000UL

static void console_init(void)
{
    REG32(UART + 0x30) = 0;       /* Disable PL011 while configuring it. */
    REG32(UART + 0x24) = 13;      /* 115200 baud from the 24 MHz clock. */
    REG32(UART + 0x28) = 1;
    REG32(UART + 0x2c) = 3 << 5; /* Eight data bits, FIFO disabled. */
    REG32(UART + 0x44) = 0x7ff;  /* Clear pending UART interrupts. */
    REG32(UART + 0x38) = 1 << 4; /* Receive interrupt. */
    REG32(UART + 0x30) = 0x301;  /* Enable UART, transmitter and receiver. */

    /* Route the PL011 interrupt (SPI 1, ID 33) to CPU 0. */
    *(volatile unsigned char *)(GIC_DIST + 0x800 + 33) = 1;
    REG32(GIC_DIST + 0x104) = 1 << 1;
    REG32(GIC_DIST) = 1;
    REG32(GIC_CPU + 4) = 0xff;
    REG32(GIC_CPU) = 1;
}

void console_putc(char c)
{
    if (c == '\n')
        console_putc('\r');
    while (REG32(UART + 0x18) & (1 << 5)) {}
    REG32(UART) = (unsigned char)c;
}

void console_print(const char *text)
{
    while (*text)
        console_putc(*text++);
}

char console_getc(void)
{
    while (REG32(UART + 0x18) & (1 << 4)) {
        /* A pending receive IRQ wakes WFI even with IRQ exceptions masked.
           Reading the byte clears the level interrupt at the device. */
        __asm__ volatile ("dsb sy\n\twfi" ::: "memory");
    }
    return (char)REG32(UART);
}

static uint64_t boot_ticks;

uint64_t timer_ticks(void)
{
    uint64_t ticks;
    __asm__ volatile ("isb; mrs %0, cntpct_el0" : "=r"(ticks));
    return ticks;
}

uint64_t timer_frequency(void)
{
    uint64_t frequency;
    __asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(frequency));
    return frequency;
}

uint64_t uptime_seconds(void)
{
    return (timer_ticks() - boot_ticks) / timer_frequency();
}

void console_uint(uint64_t value)
{
    char digits[20];
    unsigned count = 0;
    do {
        digits[count++] = '0' + value % 10;
        value /= 10;
    } while (value);
    while (count)
        console_putc(digits[--count]);
}

uint32_t wall_seconds(void)
{
    return REG32(0x09010000UL); /* PL031 RTC data register on QEMU virt. */
}

void memory_report(void)
{
    extern char __stack_top[];
    const uint64_t total = SOLIN_RAM_MIB * 1024ul;
    /* The boot reservation starts at RAM base; the linker places the kernel
       image, static buffers, page tables and kernel stack before __stack_top.
       The separately mapped user stack is reserved even while the shell runs. */
    uint64_t reserved = ((uintptr_t)__stack_top - 0x40000000ul + SOLIN_PAGE_SIZE - 1)
                        / SOLIN_PAGE_SIZE * (SOLIN_PAGE_SIZE / 1024) + SOLIN_STACK_SIZE / 1024;
    console_print("RAM (KiB)  total ");
    console_uint(total);
    console_print("  reserved ");
    console_uint(reserved);
    console_print("  free ");
    console_uint(total - reserved);
    console_putc('\n');
}

static void psci(uint32_t function)
{
    register unsigned long function_id __asm__("x0") = function;
    __asm__ volatile ("hvc #0" : "+r"(function_id) :: "memory");
    console_print("Firmware request failed.\n");
}

void poweroff(void)
{
    console_print("Powering off.\n");
    psci(0x84000008);
}

void reboot(void)
{
    console_print("Rebooting.\n");
    psci(0x84000009);
}

void kernel_main(void)
{
    boot_ticks = timer_ticks();
    console_init();
    user_init();
    console_print("Solin | ARM64\nType help for commands.\n");
    if (!store_load())
        console_print("Storage unavailable. File changes are disabled.\n");
    shell_run();
}
