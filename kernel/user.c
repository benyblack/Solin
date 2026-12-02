#include "solin.h"
#include "program.h"
#include "store.h"
#include <string.h>
#include "user_abi.h"
#include <stdbool.h>
#include <stddef.h>

/* ARM64 stage 1 mappings for the QEMU virt board. Only the application page
   and its stack grant access to EL0. Device memory is privileged and XN. */
#define TABLE_OR_PAGE 3ul
#define BLOCK 1ul
#define NORMAL (1ul << 2)         /* MAIR attribute 1, non-cacheable RAM */
#define USER (1ul << 6)
#define READ_ONLY (1ul << 7)
#define INNER_SHAREABLE (3ul << 8)
#define ACCESSED (1ul << 10)
#define PRIV_XN (1ul << 53)
#define USER_XN (1ul << 54)

static _Alignas(4096) uint64_t root[512], ram[512], app[512];
/* Load through the kernel's privileged identity mapping. The EL0 alias
   stays read-only and executable throughout the life of the VM. */
static _Alignas(4096) uint8_t user_code[SOLIN_PAGE_SIZE];
static uint8_t image[PROGRAM_MAX];
extern char exception_vectors[];
extern int user_enter(uintptr_t entry, uintptr_t stack);

void user_init(void)
{
    const uint64_t normal_ram = NORMAL | INNER_SHAREABLE | ACCESSED;
    root[0] = BLOCK | ACCESSED | PRIV_XN | USER_XN;
    root[1] = (uintptr_t)ram | TABLE_OR_PAGE;
    ram[0] = 0x40000000ul | BLOCK | normal_ram | USER_XN;
    ram[1] = (uintptr_t)app | TABLE_OR_PAGE;
    app[0] = (uintptr_t)user_code | normal_ram | TABLE_OR_PAGE | USER | READ_ONLY | PRIV_XN;
    for (uintptr_t p = SOLIN_USER_STACK; p < SOLIN_USER_STACK + SOLIN_STACK_SIZE; p += SOLIN_PAGE_SIZE)
        app[(p - SOLIN_USER_TEXT) / SOLIN_PAGE_SIZE] =
            p | normal_ram | TABLE_OR_PAGE | USER | PRIV_XN | USER_XN;

    /* 39-bit TTBR0, 4 KiB granule, TTBR1 walks disabled. MAIR entry 0 is
       Device-nGnRnE and entry 1 is Normal Non-cacheable. */
    uint64_t tcr = 25ul | (3ul << 12) | (1ul << 23);
    uint64_t control;
    __asm__ volatile ("msr vbar_el1, %1\n"
                      "dsb sy\n"
                      "msr mair_el1, %2\n"
                      "msr tcr_el1, %3\n"
                      "msr ttbr0_el1, %4\n"
                      "isb\n"
                      "tlbi vmalle1\n"
                      "dsb sy\n"
                      "isb\n"
                      "mrs %0, sctlr_el1"
                      : "=r"(control)
                      : "r"(exception_vectors), "r"(0x4400ul), "r"(tcr), "r"(root)
                      : "memory");
    control |= 1; /* Enable translation at EL1 and EL0. */
    __asm__ volatile ("msr sctlr_el1, %0\n\tisb" :: "r"(control) : "memory");
}

/* The shell owns PID 1; the synchronous user runner can hold one child. */
static uint64_t next_pid = 2;
static uint64_t foreground_pid;
static const char *foreground_name;

void process_report(void)
{
    console_print("PID  STATE    COMMAND\n");
    console_print(foreground_name ? "1    waiting  shell\n" : "1    running  shell\n");
    if (foreground_name) {
        console_uint(foreground_pid);
        console_print("    running  ");
        console_print(foreground_name);
        console_putc('\n');
    }
}

void run_program(unsigned slot)
{
    struct program program;
    unsigned size = store_program_size(slot);
    if (!size) {
        console_print("This file is not executable.\n");
        return;
    }
    if (!store_read_program(slot, image)) {
        console_print("Cannot read program or checksum mismatch.\n");
        return;
    }
    if (!program_parse(image, size, &program)) {
        console_print("Unsupported Solin executable.\n");
        return;
    }
    memset(user_code, 0, sizeof(user_code));
    memcpy(user_code, program.code, program.bytes);
    /* Both aliases use non-cacheable RAM. Synchronize instruction fetch
       after replacing the previous program at the same virtual address. */
    __asm__ volatile ("dsb ish; ic iallu; dsb ish; isb" ::: "memory");
    memset((void *)SOLIN_USER_STACK, 0, SOLIN_STACK_SIZE);
    foreground_pid = next_pid++;
    foreground_name = store_files()[slot].name;
    int status = user_enter(program.entry, SOLIN_USER_STACK + SOLIN_STACK_SIZE);
    foreground_name = NULL;
    if (status > 0) {
        console_print("Program exited with status ");
        console_uint(status);
        console_putc('\n');
    }
}

static bool within(uintptr_t address, size_t bytes, uintptr_t base, size_t size)
{
    return address >= base && address - base < size && bytes <= size - (address - base);
}

/* AAPCS returns this pair in x0/x1 for the exception handler. */
struct trap_result { long value; unsigned long finished; };

struct trap_result user_trap(uintptr_t arg, size_t length, uint64_t syndrome, unsigned long call)
{
    if ((syndrome >> 26) != 0x15 || (syndrome & 0xffff) != 0) {
        console_print("Program stopped on a user exception.\n");
        return (struct trap_result){-1, 1};
    }
    switch (call) {
    case SOLIN_SYS_PS:
        process_report();
        return (struct trap_result){0, 0};
    case SOLIN_SYS_EXIT:
        return (struct trap_result){arg & 255, 1};
    case SOLIN_SYS_WRITE:
        if (!length)
            return (struct trap_result){0, 0};
        if (!within(arg, length, SOLIN_USER_TEXT, SOLIN_PAGE_SIZE) &&
            !within(arg, length, SOLIN_USER_STACK, SOLIN_STACK_SIZE))
            break;
        for (size_t i = 0; i < length; ++i)
            console_putc(((const char *)arg)[i]);
        return (struct trap_result){(long)length, 0};
    }
    return (struct trap_result){-1, 0};
}
