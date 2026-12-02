#include "solin.h"
#include "file_syscalls.h"
#include "program.h"
#include "store.h"
#include "user_abi.h"
#include <string.h>

/* ARM64 stage 1 descriptors, using Normal Non-cacheable RAM for both
   aliases of process memory. Only the current process's alias grants EL0 access. */
#define TABLE_OR_PAGE 3ul
#define BLOCK 1ul
#define NORMAL (1ul << 2)
#define USER (1ul << 6)
#define READ_ONLY (1ul << 7)
#define INNER_SHAREABLE (3ul << 8)
#define ACCESSED (1ul << 10)
#define PRIV_XN (1ul << 53)
#define USER_XN (1ul << 54)

#define BLOCK_SIZE 0x200000ul
#define RAM_BASE 0x40000000ul
#define POOL_BASE 0x40800000ul
#define PROCESS_COUNT 8
#define LEGACY_STACK_BASE (SOLIN_USER_TEXT + 4 * SOLIN_PAGE_SIZE)
#define LEGACY_STACK_SIZE (4 * SOLIN_PAGE_SIZE)

_Static_assert(POOL_BASE + PROCESS_COUNT * BLOCK_SIZE <= RAM_BASE + SOLIN_RAM_MIB * 1024ul * 1024,
               "RAM configuration is too small for the process pool");

struct address_space {
    uint64_t root[512], ram[512], app[512];
};

/* This layout is also used by the exception vectors in user_entry.S. */
struct user_context {
    uint64_t x[31], sp, pc, pstate, tpidr, tpidrro;
};

_Static_assert(sizeof(struct user_context) == 288 && offsetof(struct user_context, tpidr) == 272,
               "assembly context layout");

struct process {
    struct user_context context;
    uintptr_t backing;
    struct address_space *tables;
    uint64_t pid;
    size_t heap_used, heap_mapped;
    bool waiting_input;
    int status;
    char name[NAME_SIZE];
};

static _Alignas(SOLIN_PAGE_SIZE) struct address_space shell_tables;
static _Alignas(SOLIN_PAGE_SIZE) struct address_space process_tables[PROCESS_COUNT];
static struct process processes[PROCESS_COUNT];
static struct process *current, *foreground;
static unsigned scheduler_next;
static uint64_t next_pid = 2;

static uint8_t image[PROGRAM_MAX];

extern char exception_vectors[];
extern void user_resume(const struct user_context *context);

static void invalidate_translations(void)
{
    __asm__ volatile ("dsb ishst; tlbi vmalle1; dsb ish; isb" ::: "memory");
}

static void switch_tables(const struct address_space *tables)
{
    __asm__ volatile ("dsb ishst; msr ttbr0_el1, %0; isb" :: "r"(tables->root) : "memory");
    invalidate_translations();
}

void user_init(void)
{
    const uint64_t normal_ram = NORMAL | INNER_SHAREABLE | ACCESSED;
    shell_tables.root[0] = BLOCK | ACCESSED | PRIV_XN | USER_XN;
    shell_tables.root[1] = (uintptr_t)shell_tables.ram | TABLE_OR_PAGE;
    shell_tables.ram[0] = RAM_BASE | BLOCK | normal_ram | USER_XN;

    /* RAM at ram[1] is the process window. Kernel data and backing memory
       live above it and remain privileged in every address space. */
    uintptr_t limit = POOL_BASE + PROCESS_COUNT * BLOCK_SIZE;
    for (uintptr_t address = RAM_BASE + 2 * BLOCK_SIZE; address < limit; address += BLOCK_SIZE)
        shell_tables.ram[(address - RAM_BASE) / BLOCK_SIZE] =
            address | BLOCK | normal_ram | PRIV_XN | USER_XN;

    for (unsigned i = 0; i < PROCESS_COUNT; ++i) {
        struct address_space *tables = &process_tables[i];
        memcpy(tables, &shell_tables, sizeof(*tables));
        tables->root[1] = (uintptr_t)tables->ram | TABLE_OR_PAGE;
        tables->ram[1] = (uintptr_t)tables->app | TABLE_OR_PAGE;
        processes[i].tables = tables;
        processes[i].backing = POOL_BASE + i * BLOCK_SIZE;
    }

    /* 39-bit TTBR0, 4 KiB granule, TTBR1 walks disabled.
       MAIR identifies Device-nGnRnE and Normal Non-cacheable. */
    uint64_t tcr = 25ul | (3ul << 12) | (1ul << 23);
    uint64_t control;
    /* The Solin ABI uses integer registers. Trap any EL0 SIMD/FP access. */
    __asm__ volatile ("mrs %0, cpacr_el1" : "=r"(control));
    control &= ~(3ul << 20);
    __asm__ volatile ("msr cpacr_el1, %0" :: "r"(control) : "memory");
    __asm__ volatile ("msr vbar_el1, %1; msr mair_el1, %2; msr tcr_el1, %3; mrs %0, sctlr_el1"
                      : "=r"(control) : "r"(exception_vectors), "r"(0x4400ul), "r"(tcr)
                      : "memory");
    switch_tables(&shell_tables);
    control |= 1; /* Enable translation at EL1 and EL0. */
    __asm__ volatile ("msr sctlr_el1, %0; isb" :: "r"(control) : "memory");
}

size_t process_memory_reserved(void)
{
    return PROCESS_COUNT * BLOCK_SIZE;
}

static void *backing_address(const struct process *process, uintptr_t address)
{
    return (void *)(process->backing + (address - SOLIN_USER_TEXT));
}

static size_t round_pages(size_t bytes)
{
    return (bytes + SOLIN_PAGE_SIZE - 1) & ~(SOLIN_PAGE_SIZE - 1ul);
}

static void map_pages(struct process *process, uintptr_t start, size_t bytes, bool executable)
{
    uint64_t flags = NORMAL | INNER_SHAREABLE | ACCESSED | TABLE_OR_PAGE | USER | PRIV_XN;
    flags |= executable ? READ_ONLY : USER_XN;
    memset(backing_address(process, start), 0, bytes);
    for (size_t offset = 0; offset < bytes; offset += SOLIN_PAGE_SIZE) {
        uintptr_t va = start + offset;
        process->tables->app[(va - SOLIN_USER_TEXT) / SOLIN_PAGE_SIZE] =
            (uintptr_t)backing_address(process, va) | flags;
    }
}

bool user_range(uintptr_t address, size_t bytes, bool writable)
{
    if (!current)
        return false;
    if (!bytes)
        return true;
    if (address < SOLIN_USER_TEXT || address - SOLIN_USER_TEXT >= BLOCK_SIZE ||
        bytes > BLOCK_SIZE - (address - SOLIN_USER_TEXT))
        return false;

    size_t first = (address - SOLIN_USER_TEXT) / SOLIN_PAGE_SIZE;
    size_t last = (address - SOLIN_USER_TEXT + bytes - 1) / SOLIN_PAGE_SIZE;
    for (size_t page = first; page <= last; ++page) {
        uint64_t descriptor = current->tables->app[page];
        if ((descriptor & (TABLE_OR_PAGE | USER)) != (TABLE_OR_PAGE | USER) ||
            (writable && (descriptor & READ_ONLY)))
            return false;
    }
    return true;
}

static uintptr_t user_allocate(size_t bytes)
{
    size_t start = (current->heap_used + 15) & ~15ul;
    if (!bytes || bytes > SOLIN_HEAP_SIZE - start)
        return 0;

    uintptr_t address = SOLIN_USER_HEAP + start;
    if (start < current->heap_mapped) {
        size_t already_mapped = current->heap_mapped - start;
        memset(backing_address(current, address), 0, bytes < already_mapped ? bytes : already_mapped);
    }
    current->heap_used = start + bytes;
    size_t mapped = round_pages(current->heap_used);
    if (mapped > current->heap_mapped) {
        map_pages(current, SOLIN_USER_HEAP + current->heap_mapped, mapped - current->heap_mapped, false);
        current->heap_mapped = mapped;
        invalidate_translations();
    }
    return address;
}

static void finish(struct process *process, int status)
{
    process->status = status;
    process->pid = 0;
}

bool process_kill(uint64_t pid)
{
    if (pid <= 1)
        return false;
    for (unsigned i = 0; i < PROCESS_COUNT; ++i) {
        if (processes[i].pid == pid) {
            finish(&processes[i], -1);
            return true;
        }
    }
    return false;
}

void process_report(void)
{
    console_print("PID  STATE       COMMAND\n");
    console_print(foreground ? "1    waiting     shell\n" : "1    running     shell\n");
    for (unsigned i = 0; i < PROCESS_COUNT; ++i) {
        const struct process *p = &processes[i];
        if (!p->pid)
            continue;
        console_uint(p->pid);
        if (p == current)
            console_print("    running     ");
        else if (p->waiting_input)
            console_print("    waiting     ");
        else
            console_print("    runnable    ");
        console_print(p->name);
        console_putc('\n');
    }
}

bool process_step(void)
{
    for (unsigned i = 0; i < PROCESS_COUNT; ++i) {
        unsigned index = (scheduler_next + i) % PROCESS_COUNT;
        struct process *process = &processes[index];
        if (!process->pid || (process->waiting_input && !console_input_ready()))
            continue;

        scheduler_next = (index + 1) % PROCESS_COUNT;
        current = process;
        switch_tables(process->tables);
        if (process->waiting_input) {
            process->context.x[0] =
                console_read_input((char *)process->context.x[0], process->context.x[1]);
            process->waiting_input = false;
        }
        /* A foreground run can service RX immediately when input can move.
           Leave IRQs from a backed-up UART masked while a reader catches up. */
        console_rx_irq(foreground && console_buffer_ready());
        timer_arm();
        user_resume(&process->context);
        timer_stop();
        console_rx_irq(true);
        switch_tables(&shell_tables);
        current = NULL;
        return true;
    }
    return false;
}

static bool load_arguments(struct process *process, unsigned argc, const char *const argv[])
{
    if (argc > SOLIN_ARG_MAX)
        return false;

    uintptr_t top = SOLIN_USER_STACK + SOLIN_STACK_SIZE;
    uintptr_t cursor = top;
    uintptr_t addresses[SOLIN_ARG_MAX + 1];
    addresses[argc] = 0;
    for (unsigned i = argc; i > 0; --i) {
        const char *arg = argv[i - 1];
        size_t bytes = 0;
        size_t room = cursor - (top - SOLIN_PAGE_SIZE);
        while (bytes < room && arg[bytes])
            ++bytes;
        if (bytes == room)
            return false;
        ++bytes;
        cursor -= bytes;
        memcpy(backing_address(process, cursor), arg, bytes);
        addresses[i - 1] = cursor;
    }

    size_t argv_size = (argc + 1) * sizeof(addresses[0]);
    cursor = (cursor - argv_size) & ~15ul;
    memcpy(backing_address(process, cursor), addresses, argv_size);
    process->context.sp = cursor;
    process->context.x[0] = argc;
    process->context.x[1] = cursor;
    return true;
}

static void load_segment(struct process *process, uintptr_t start,
                         const struct program_segment *segment, bool executable)
{
    if (segment->memory_size) {
        map_pages(process, start, round_pages(segment->memory_size), executable);
        memcpy(backing_address(process, start), segment->data, segment->file_size);
    }
}

uint64_t run_program(unsigned slot, bool background, unsigned argc,
                     const char *const argv[], int *status)
{
    unsigned size = store_program_size(slot);
    if (!size) {
        console_print("This file is not executable.\n");
        return 0;
    }

    struct process *process = NULL;
    for (unsigned i = 0; i < PROCESS_COUNT; ++i) {
        if (!processes[i].pid) {
            process = &processes[i];
            break;
        }
    }
    if (!process) {
        console_print("Process table is full.\n");
        return 0;
    }

    if (!store_read_program(slot, image)) {
        console_print("Cannot read program or checksum mismatch.\n");
        return 0;
    }
    struct program program;
    if (!program_parse(image, size, &program)) {
        console_print("Unsupported Solin executable.\n");
        return 0;
    }

    memset(process->tables->app, 0, sizeof(process->tables->app));
    process->context = (struct user_context){.pc = program.entry, .pstate = 0x340};
    load_segment(process, SOLIN_USER_TEXT, &program.text, true);
    load_segment(process, SOLIN_USER_DATA, &program.data, false);
    map_pages(process, SOLIN_USER_STACK, SOLIN_STACK_SIZE, false);
    if (program.legacy_stack)
        map_pages(process, LEGACY_STACK_BASE, LEGACY_STACK_SIZE, false);
    if (!load_arguments(process, argc, argv)) {
        console_print("Program arguments are too large.\n");
        return 0;
    }

    /* Ensure instructions are visible at the EL0 alias after copying. */
    __asm__ volatile ("dsb ish; ic iallu; dsb ish; isb" ::: "memory");
    process->heap_used = 0;
    process->heap_mapped = 0;
    process->waiting_input = false;
    memcpy(process->name, store_files()[slot].name, sizeof(process->name));
    uint64_t pid = next_pid++;
    process->pid = pid;

    if (background) {
        console_putc('[');
        console_uint(pid);
        console_print("] ");
        console_print(process->name);
        console_putc('\n');
    } else {
        foreground = process;
        while (process->pid) {
            if (console_buffer_input()) {
                console_print("^C\n");
                finish(process, -1);
            } else if (!process_step()) {
                console_wait();
            }
        }
        foreground = NULL;
        if (status)
            *status = process->status;
    }
    return pid;
}

/* Return true to resume the same frame directly. Returning false yields
   to the scheduler on the suspended kernel stack. */
bool user_trap(struct user_context *frame, bool irq)
{
    if (irq) {
        acknowledge_irq();
        current->context = *frame;
        return false;
    }

    uint64_t syndrome;
    __asm__ volatile ("mrs %0, esr_el1" : "=r"(syndrome));
    if ((syndrome >> 26) != 0x15 || (syndrome & 0xffff) != 0) {
        console_print("Program stopped on a user exception.\n");
        finish(current, -1);
        return false;
    }

    uintptr_t arg = frame->x[0];
    size_t length = frame->x[1];
    long result = -1;
    switch (frame->x[8]) {
    case SOLIN_SYS_EXIT:
        finish(current, arg & 255);
        return false;
    case SOLIN_SYS_PS:
        process_report();
        result = 0;
        break;
    case SOLIN_SYS_WRITE:
        if (user_range(arg, length, false)) {
            for (size_t i = 0; i < length; ++i)
                console_putc(((const char *)arg)[i]);
            result = length;
        }
        break;
    case SOLIN_SYS_CONSOLE_READ:
        if (!length) {
            result = 0;
        } else if (current == foreground && user_range(arg, length, true)) {
            if (!console_input_ready()) {
                current->waiting_input = true;
                current->context = *frame;
                return false;
            }
            result = console_read_input((char *)arg, length);
        }
        break;
    case SOLIN_SYS_ALLOC:
        result = user_allocate(arg);
        break;
    case SOLIN_SYS_FILE_READ:
    case SOLIN_SYS_FILE_WRITE:
    case SOLIN_SYS_DIR_ENTRY:
    case SOLIN_SYS_FILE_STAT:
        result = file_syscall(frame->x[8], arg, length, frame->x[2], frame->x[3]);
        break;
    }
    frame->x[0] = result;
    return true;
}
