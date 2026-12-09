#include "arch.h"
#include "audio.h"
#include "display.h"
#include "netdev.h"
#include "rng.h"
#include "kernel_boot.h"
#include "banner.h"
#include "linux_terminal.h"
#include "solin.h"
#include "store.h"
#include "user_abi.h"

/* Hardware addresses for QEMU virt with GICv2. */
#define REG32(address) (*(volatile unsigned int *)(address))
#define UART 0x09000000UL
#define GIC_DIST 0x08000000UL
#define GIC_CPU 0x08010000UL
#define VIRTUAL_TIMER_IRQ 27

static void interrupt_cpu_init(void)
{
    REG32(GIC_DIST + 0x100) = 1 << VIRTUAL_TIMER_IRQ;
    REG32(GIC_CPU + 4) = 0xff;
    REG32(GIC_CPU) = 1;
}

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
    interrupt_cpu_init();
}

static void hardware_putc(char c)
{
    while (REG32(UART + 0x18) & (1 << 5)) {}
    REG32(UART) = (unsigned char)c;
}

void console_putc(char c)
{
    if (c == '\n')
        hardware_putc('\r');
    hardware_putc(c);
}

void console_print(const char *text)
{
    while (*text)
        console_putc(*text++);
}

static bool skip_lf;
static char input[4096];
static size_t input_head, input_count;
static uint64_t input_full_since;
static bool input_overflow;

const struct linux_termios linux_default_termios = {
    .iflag = LINUX_ICRNL | LINUX_IXON,
    .oflag = LINUX_OPOST | LINUX_ONLCR,
    .cflag = 0xbf, /* B38400 | CS8 | CREAD */
    .lflag = LINUX_ISIG | LINUX_ICANON | LINUX_ECHO | LINUX_ECHOE |
             LINUX_ECHOK | LINUX_ECHOCTL | LINUX_ECHOKE | LINUX_IEXTEN,
    .cc = {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26, 0, 18, 15, 23, 22},
};
static struct linux_termios termios;
static bool linux_terminal;

struct linux_termios console_get_termios(void)
{
    return linux_terminal ? termios : linux_default_termios;
}

void console_set_termios(const struct linux_termios *mode)
{
    if (mode)
        termios = *mode;
    if (linux_terminal != (mode != NULL)) {
        /* Discard only the second half of a pending native CRLF pair. */
        if (skip_lf && input_count && input[input_head] == '\n') {
            input_head = (input_head + 1) % sizeof(input);
            --input_count;
        }
        skip_lf = false;
    }
    linux_terminal = mode != NULL;
}

void console_terminal_putc(char c)
{
    if (!linux_terminal || (termios.oflag & (LINUX_OPOST | LINUX_ONLCR)) ==
                           (LINUX_OPOST | LINUX_ONLCR))
        console_putc(c);
    else
        hardware_putc(c);
}

bool console_linux_interrupts(void)
{
    return linux_terminal && (termios.lflag & LINUX_ISIG) && termios.cc[LINUX_VINTR];
}

bool console_has_termios(void)
{
    return linux_terminal;
}

static int hardware_poll(void)
{
    return REG32(UART + 0x18) & (1 << 4) ? -1 : (int)(REG32(UART) & 255);
}

void console_flush_input(void)
{
    input_count = 0;
    input_full_since = 0;
    input_overflow = false;
    skip_lf = false;
    while (hardware_poll() >= 0) {}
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

static char input_byte(size_t offset)
{
    return input[(input_head + offset) % sizeof(input)];
}

static bool control_byte(char byte, unsigned cc)
{
    return termios.cc[cc] && (unsigned char)byte == termios.cc[cc];
}

static bool line_end(char byte)
{
    return byte == '\n' || (linux_terminal ? control_byte(byte, LINUX_VEOF) : byte == '\r');
}

static void finish_console_interrupt(size_t offset)
{
    /* Ctrl-C cancels the line being entered. Complete lines and input
       typed after Ctrl-C still reach the next foreground reader. */
    size_t cursor = offset;
    if (!linux_terminal || !(termios.lflag & LINUX_NOFLSH))
        while (cursor && !line_end(input_byte(cursor - 1)))
            --cursor;
    if (offset < input_count) {
        for (size_t i = offset + 1; i < input_count; ++i)
            input[(input_head + cursor++) % sizeof(input)] = input_byte(i);
    }
    input_count = cursor;
    input_full_since = 0;
    input_overflow = false;
    if (linux_terminal && (termios.lflag & LINUX_ECHO)) {
        unsigned c = termios.cc[LINUX_VINTR];
        if (c < 32 && (termios.lflag & LINUX_ECHOCTL)) {
            hardware_putc('^');
            hardware_putc('@' + c);
        } else {
            console_terminal_putc(c);
        }
    }
}

/* Process the Linux line discipline before appending a byte to the buffer. */
static int linux_input_byte(int c)
{
    if (termios.iflag & LINUX_ISTRIP)
        c &= 127;
    if (c == '\r') {
        if (termios.iflag & LINUX_IGNCR)
            return -1;
        if (termios.iflag & LINUX_ICRNL)
            c = '\n';
    } else if (c == '\n' && (termios.iflag & LINUX_INLCR)) {
        c = '\r';
    }
    bool echo = termios.lflag & LINUX_ECHO;
    if ((termios.lflag & LINUX_ICANON) &&
        (control_byte(c, LINUX_VERASE) || control_byte(c, LINUX_VKILL))) {
        bool kill = control_byte(c, LINUX_VKILL);
        while (input_count && !line_end(input_byte(input_count - 1))) {
            --input_count;
            if (echo && (termios.lflag & LINUX_ECHOE))
                console_print("\b \b");
            if (!kill)
                break;
        }
        return -1;
    }
    if ((termios.lflag & LINUX_ICANON) && control_byte(c, LINUX_VEOF))
        return c;
    if (echo || (c == '\n' && (termios.lflag & LINUX_ECHONL))) {
        if (c < 32 && c != '\n' && c != '\t' && (termios.lflag & LINUX_ECHOCTL)) {
            hardware_putc('^');
            hardware_putc('@' + c);
        } else {
            console_terminal_putc(c);
        }
    }
    return c;
}

bool console_buffer_input(bool interruptible)
{
    /* A line and its following Ctrl-C can arrive in the same UART burst.
       The job may become foreground after that byte was first queued. */
    unsigned interrupt = linux_terminal ? termios.cc[LINUX_VINTR] : 3;
    if (interruptible && !linux_terminal)
        for (size_t i = 0; i < input_count; ++i) {
            if ((unsigned char)input_byte(i) != interrupt)
                continue;
            finish_console_interrupt(i);
            return true;
        }

    for (size_t i = 0; i < sizeof(input) && console_buffer_ready(); ++i) {
        int c = hardware_poll();
        if (c < 0)
            break;
        if (interruptible && (unsigned)c == interrupt) {
            finish_console_interrupt(input_count);
            return true;
        }
        if (linux_terminal) {
            c = linux_input_byte(c);
            if (c < 0)
                continue;
        }
        if (input_count == sizeof(input)) {
            if (!input_overflow)
                console_print("\nConsole input buffer full. Extra input was dropped.\n");
            input_overflow = true;
            continue;
        }
        input[(input_head + input_count) % sizeof(input)] = c;
        ++input_count;
    }
    return false;
}

static char pop_input(void)
{
    char c = input[input_head];
    input_head = (input_head + 1) % sizeof(input);
    --input_count;
    input_full_since = 0;
    input_overflow = false;
    skip_lf = !linux_terminal && c == '\r';
    return c;
}

bool console_input_ready(void)
{
    if (linux_terminal && (termios.lflag & LINUX_ICANON)) {
        for (size_t i = 0; i < input_count; ++i)
            if (line_end(input_byte(i)))
                return true;
        return input_count == sizeof(input);
    }
    if (skip_lf && input_count && input[input_head] == '\n')
        pop_input();
    return input_count != 0;
}

static unsigned console_read_minimum(void)
{
    if (!linux_terminal || (termios.lflag & LINUX_ICANON) || termios.cc[LINUX_VTIME])
        return 1;
    return termios.cc[LINUX_VMIN];
}

bool console_read_ready(size_t capacity)
{
    unsigned minimum = console_read_minimum();
    return !minimum || (console_input_ready() && input_count >= (minimum < capacity ? minimum : capacity));
}

bool console_poll_ready(void)
{
    return console_input_ready() && input_count >= console_read_minimum();
}

size_t console_read_input(char *buffer, size_t capacity)
{
    size_t read = 0;
    if (linux_terminal && (termios.lflag & LINUX_ICANON)) {
        while (read < capacity && input_count) {
            char byte = pop_input();
            if (control_byte(byte, LINUX_VEOF))
                break;
            buffer[read++] = byte;
            if (byte == '\n')
                break;
        }
    } else {
        while (read < capacity && console_input_ready())
            buffer[read++] = pop_input();
    }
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

void interrupt_cpu(unsigned cpu)
{
    /* Send SGI 0 to a single GICv2 CPU interface. */
    REG32(GIC_DIST + 0xf00) = 1u << (16 + cpu);
}

uint64_t uptime_ticks(void)
{
    return timer_ticks() - boot_ticks;
}

uint64_t uptime_seconds(void)
{
    return uptime_ticks() / timer_frequency();
}

uint64_t uptime_millis(void)
{
    uint64_t elapsed = uptime_ticks();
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
    rng_init();
    display_init();
    audio_init();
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

void secondary_main(void)
{
    interrupt_cpu_init();
    process_secondary();
}
