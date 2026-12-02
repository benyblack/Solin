#include "arch.h"
#include "netdev.h"
#include "kernel_boot.h"
#include "banner.h"
#include "solin.h"
#include "store.h"
#include "user_abi.h"

/* Hardware addresses for the single-core QEMU virt machine with GICv2. */
#define REG32(address) (*(volatile unsigned int *)(address))
#define UART 0x09000000UL
#define GIC_DIST 0x08000000UL
#define GIC_CPU 0x08010000UL
#define VIRTUAL_TIMER_IRQ 27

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
    REG32(GIC_DIST + 0x100) = 1 << VIRTUAL_TIMER_IRQ;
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

static bool skip_lf;
static char input[4096];
static size_t input_head, input_count, input_interrupts;
static uint64_t input_full_since;
static bool input_overflow;

static int hardware_poll(void)
{
    return REG32(UART + 0x18) & (1 << 4) ? -1 : (int)(REG32(UART) & 255);
}

void console_rx_irq(bool enabled)
{
    REG32(UART + 0x38) = enabled ? 1 << 4 : 0;
}

bool console_buffer_ready(void)
{
    if (input_count < sizeof(input) || input_overflow)
        return true;

    uint64_t now = timer_ticks();
    if (!input_full_since)
        input_full_since = now;
    /* Let a foreground reader make room before discarding bytes in
       front of a possible Ctrl-C for a job that never reads input. */
    return now - input_full_since >= timer_frequency() / 4;
}

static void finish_console_interrupt(size_t offset)
{
    /* Ctrl-C cancels the line being entered. Complete lines and input
       typed after Ctrl-C still reach the next foreground reader. */
    size_t cursor = offset;
    while (cursor) {
        char byte = input[(input_head + cursor - 1) % sizeof(input)];
        if (byte == '\r' || byte == '\n')
            break;
        --cursor;
    }
    if (offset < input_count) {
        for (size_t i = offset + 1; i < input_count; ++i)
            input[(input_head + cursor++) % sizeof(input)] = input[(input_head + i) % sizeof(input)];
        --input_interrupts;
    }
    input_count = cursor;
    input_full_since = 0;
    input_overflow = false;
}

bool console_buffer_input(bool interruptible)
{
    /* A line and its following Ctrl-C can arrive in the same UART burst.
       The job may become foreground after that byte was first queued. */
    if (interruptible && input_interrupts) {
        size_t index = 0;
        while (input[(input_head + index) % sizeof(input)] != 3)
            ++index;
        finish_console_interrupt(index);
        return true;
    }

    for (size_t i = 0; i < sizeof(input) && console_buffer_ready(); ++i) {
        int c = hardware_poll();
        if (c < 0)
            break;
        if (c == 3 && interruptible) {
            finish_console_interrupt(input_count);
            return true;
        }
        if (input_count == sizeof(input)) {
            if (!input_overflow)
                console_print("\nConsole input buffer full. Extra input was dropped.\n");
            input_overflow = true;
            continue;
        }
        input[(input_head + input_count) % sizeof(input)] = c;
        ++input_count;
        if (c == 3)
            ++input_interrupts;
    }
    return false;
}

static char pop_input(void)
{
    char c = input[input_head];
    input_head = (input_head + 1) % sizeof(input);
    --input_count;
    if (c == 3)
        --input_interrupts;
    input_full_since = 0;
    input_overflow = false;
    skip_lf = c == '\r';
    return c;
}

bool console_input_ready(void)
{
    if (skip_lf && input_count && input[input_head] == '\n')
        pop_input();
    return input_count != 0;
}

size_t console_read_input(char *buffer, size_t capacity)
{
    size_t read = 0;
    while (read < capacity && console_input_ready())
        buffer[read++] = pop_input();
    return read;
}

void console_wait(void)
{
    /* A pending receive IRQ wakes WFI even while the kernel masks IRQs. */
    arch_wait();
}

static uint64_t boot_ticks;

uint64_t timer_ticks(void)
{
    return arch_timer_ticks();
}

uint64_t timer_frequency(void)
{
    return arch_timer_frequency();
}

void timer_arm(void)
{
    arch_timer_arm(timer_frequency() / 100);
}

void timer_stop(void)
{
    arch_timer_stop();
}

void acknowledge_irq(void)
{
    uint32_t ack = REG32(GIC_CPU + 0x0c);
    if ((ack & 0x3ff) == VIRTUAL_TIMER_IRQ)
        timer_stop();
    if ((ack & 0x3ff) < 1020)
        REG32(GIC_CPU + 0x10) = ack;
}

uint64_t uptime_seconds(void)
{
    return (timer_ticks() - boot_ticks) / timer_frequency();
}

uint64_t uptime_millis(void)
{
    uint64_t elapsed = timer_ticks() - boot_ticks;
    uint64_t frequency = timer_frequency();
    return elapsed / frequency * 1000 + elapsed % frequency * 1000 / frequency;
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

void memory_info(struct solin_memory_info *info)
{
    extern char __kernel_code_end[], __kernel_data_base[], __stack_top[];
    const uint64_t total = SOLIN_RAM_MIB * 1024ul;
    uint64_t low = ((uintptr_t)__kernel_code_end - 0x40000000ul + SOLIN_PAGE_SIZE - 1)
                   & ~(SOLIN_PAGE_SIZE - 1ul);
    uint64_t high = (uintptr_t)__stack_top - (uintptr_t)__kernel_data_base;
    uint64_t reserved = (low + high + process_memory_reserved() + 1023) / 1024;
    *info = (struct solin_memory_info){total, reserved, total - reserved};
}

static void psci(uint32_t function)
{
    arch_psci(function);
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

void kernel_main(uint64_t boot_magic, uint64_t boot_generation)
{
    boot_ticks = timer_ticks();
    console_init();
    user_init();
    netdev_init();
    console_print(SOLIN_BANNER "\nType help for commands.\n");
    if (!store_load())
        console_print("Storage unavailable. File changes are disabled.\n");
    else if (store_package_trial_pending()) {
        if (store_package_trial_recover())
            console_print("Recovered interrupted service trial.\n");
        else
            console_print("Could not recover interrupted service trial.\n");
    }
    kernel_boot_begin(boot_magic, boot_generation);
    process_boot();
}
