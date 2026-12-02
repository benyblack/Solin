#include "arch.h"
#include "netdev.h"
#include "tcp.h"
#include "ipv4.h"
#include "solin.h"
#include "fd.h"
#include "fd_abi.h"
#include "file_syscalls.h"
#include "kernel_boot.h"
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
#define LEGACY_STACK_BASE (SOLIN_USER_TEXT + 4 * SOLIN_PAGE_SIZE)
#define LEGACY_STACK_SIZE (4 * SOLIN_PAGE_SIZE)

_Static_assert(POOL_BASE + SOLIN_PROCESS_MAX * BLOCK_SIZE <= RAM_BASE + SOLIN_RAM_MIB * 1024ul * 1024,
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
    struct fd_table descriptors;
    uintptr_t backing;
    struct address_space *tables;
    uint64_t pid, parent, group, group_owner;
    size_t heap_used, heap_mapped, legacy_written;
    struct ipv4_ping_state ping;
    uint64_t socket_deadline;
    unsigned cwd;
    bool blocked, exited, terminal_raw, boot_shell;
    int status;
    char name[NAME_SIZE];
};

static _Alignas(SOLIN_PAGE_SIZE) struct address_space kernel_tables;
static _Alignas(SOLIN_PAGE_SIZE) struct address_space process_tables[SOLIN_PROCESS_MAX];
static struct process processes[SOLIN_PROCESS_MAX];
static struct process *current;
static unsigned scheduler_next;
static uint64_t next_pid = 1, foreground_group, foreground_owner;

static uint8_t image[PROGRAM_MAX];

extern char exception_vectors[];
extern void user_resume(const struct user_context *context);

void user_init(void)
{
    const uint64_t normal_ram = NORMAL | INNER_SHAREABLE | ACCESSED;
    kernel_tables.root[0] = BLOCK | ACCESSED | PRIV_XN | USER_XN;
    kernel_tables.root[1] = (uintptr_t)kernel_tables.ram | TABLE_OR_PAGE;
    kernel_tables.ram[0] = RAM_BASE | BLOCK | normal_ram | USER_XN;

    /* RAM at ram[1] is the process window. Kernel data and backing memory
       live above it and remain privileged in every address space. */
    uintptr_t limit = POOL_BASE + SOLIN_PROCESS_MAX * BLOCK_SIZE;
    for (uintptr_t address = RAM_BASE + 2 * BLOCK_SIZE; address < limit; address += BLOCK_SIZE)
        kernel_tables.ram[(address - RAM_BASE) / BLOCK_SIZE] =
            address | BLOCK | normal_ram | PRIV_XN | USER_XN;

    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct address_space *tables = &process_tables[i];
        memcpy(tables, &kernel_tables, sizeof(*tables));
        tables->root[1] = (uintptr_t)tables->ram | TABLE_OR_PAGE;
        tables->ram[1] = (uintptr_t)tables->app | TABLE_OR_PAGE;
        processes[i].tables = tables;
        processes[i].backing = POOL_BASE + i * BLOCK_SIZE;
    }

    /* 39-bit TTBR0, 4 KiB granule, TTBR1 walks disabled.
       MAIR identifies Device-nGnRnE and Normal Non-cacheable. */
    uint64_t tcr = 25ul | (3ul << 12) | (1ul << 23);
    uint64_t control = arch_configure_translation(exception_vectors, 0x4400ul, tcr);
    arch_switch_tables(kernel_tables.root);
    arch_enable_translation(control | 1);
}

size_t process_memory_reserved(void)
{
    return SOLIN_PROCESS_MAX * BLOCK_SIZE;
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
        arch_invalidate_translations();
    }
    return address;
}

static struct process *find_process(uint64_t pid)
{
    if (pid) {
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            if (processes[i].pid == pid)
                return &processes[i];
        }
    }
    return NULL;
}

static bool group_active(uint64_t group)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && p->group == group && !p->exited)
            return true;
    }
    return false;
}

static bool child_group(const struct process *parent, uint64_t group)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && p->parent == parent->pid && p->group == group)
            return true;
    }
    return false;
}

static bool process_terminal_foreground(void)
{
    return current->group == foreground_group;
}

static bool can_select_foreground(void)
{
    return process_terminal_foreground() || current->pid == foreground_owner;
}

static long select_foreground(uint64_t group)
{
    if (!can_select_foreground())
        return -1;
    if (group == 0) {
        current->terminal_raw = true;
        foreground_group = current->group;
        foreground_owner = current->group_owner;
    } else {
        if (group == current->group || !child_group(current, group) || !group_active(group))
            return -1;
        foreground_group = group;
        foreground_owner = current->pid;
    }
    return 0;
}

static void finish(struct process *process, int status)
{
    if (process->pid == 1 || process->boot_shell)
        kernel_boot_shell_lost();
    process->status = status;
    process->exited = true;
    process->blocked = false;
    ipv4_ping_cancel(&process->ping);
    fd_close_all(&process->descriptors);

    struct process *init = find_process(1);
    bool init_alive = init && !init->exited;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *child = &processes[i];
        if (child->pid && child->parent == process->pid) {
            child->parent = init_alive ? 1 : 0;
            if (!init_alive && child->exited)
                child->pid = 0;
        }
    }

    if (process->group == foreground_group && !group_active(foreground_group)) {
        const struct process *owner = find_process(foreground_owner);
        if (!owner || owner->exited)
            owner = init_alive ? init : NULL;
        foreground_group = owner ? owner->group : 0;
        foreground_owner = owner ? owner->group_owner : 0;
    }
    if (!process->parent || !find_process(process->parent))
        process->pid = 0;
}

static void service_console(void)
{
    bool interruptible = foreground_group > 1;
    for (unsigned i = 0; interruptible && i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && p->group == foreground_group && !p->exited && p->terminal_raw)
            interruptible = false;
    }
    if (!console_buffer_input(interruptible))
        return;

    uint64_t group = foreground_group;
    console_print("^C\n");
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (p->pid && p->group == group && !p->exited)
            finish(p, SOLIN_PROCESS_INTERRUPTED);
    }
}

static long process_kill(uint64_t pid)
{
    struct process *p = find_process(pid);
    if (pid <= 1 || !p || p->exited)
        return -1;
    finish(p, SOLIN_PROCESS_INTERRUPTED);
    return 0;
}

enum { PROCESS_WAIT_BLOCKED = -1001 };

static struct process *wait_child(const struct process *parent, uint64_t pid, bool *has_child)
{
    *has_child = false;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (p->pid && p->parent == parent->pid && (!pid || p->pid == pid)) {
            *has_child = true;
            if (p->exited)
                return p;
        }
    }
    return NULL;
}

static long process_wait(uint64_t pid, uintptr_t address, unsigned long flags)
{
    if ((flags & ~SOLIN_WAIT_NOHANG) || (address && !user_range(address, sizeof(int), true)))
        return -1;
    bool has_child;
    struct process *p = wait_child(current, pid, &has_child);
    if (!has_child)
        return -1;
    if (!p)
        return flags & SOLIN_WAIT_NOHANG ? 0 : PROCESS_WAIT_BLOCKED;
    if (address)
        memcpy((void *)address, &p->status, sizeof(p->status));
    uint64_t reaped = p->pid;
    p->pid = 0;
    return reaped;
}

static unsigned process_state(const struct process *p)
{
    if (p->exited)
        return SOLIN_PROCESS_EXITED;
    if (p == current)
        return SOLIN_PROCESS_RUNNING;
    return p->blocked ? SOLIN_PROCESS_WAITING : SOLIN_PROCESS_RUNNABLE;
}

static long process_info(unsigned long index, uintptr_t address)
{
    if (!user_range(address, sizeof(struct solin_process_info), true))
        return -1;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (!p->pid)
            continue;
        if (index) {
            --index;
            continue;
        }
        struct solin_process_info info = {.pid = p->pid, .state = process_state(p)};
        memcpy(info.name, p->name, sizeof(info.name));
        memcpy((void *)address, &info, sizeof(info));
        return 1;
    }
    return 0;
}

static void process_report(void)
{
    static const char *const states[] = {"running", "runnable", "waiting", "exited"};
    console_print("PID  STATE       COMMAND\n");
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (!p->pid)
            continue;
        console_uint(p->pid);
        console_print("    ");
        console_print(states[process_state(p)]);
        console_print("    ");
        console_print(p->name);
        console_putc('\n');
    }
}

const char *process_lookup(const char *name, bool directory_suffix, struct path *path)
{
    return store_lookup_at(current ? current->cwd : ROOT_SLOT, name, directory_suffix, path);
}

bool process_uses_directory(unsigned slot)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && !p->exited && p->cwd == slot)
            return true;
    }
    return false;
}

static long process_chdir(uintptr_t address)
{
    struct path path;
    long result = user_path(address, false, &path);
    if (result < 0)
        return result;
    if (path.slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (!store_directory(path.slot))
        return SOLIN_FILE_NOT_DIRECTORY;
    current->cwd = path.slot;
    return 0;
}

static long process_getcwd(uintptr_t address, size_t capacity)
{
    const struct file *files = store_files();
    size_t length = 0;
    for (unsigned slot = current->cwd; slot != ROOT_SLOT; slot = store_parent(slot))
        length += 1 + strlen(files[slot].name);
    if (!length)
        length = 1;
    if (capacity <= length)
        return SOLIN_FILE_BUFFER_SMALL;
    if (!user_range(address, length + 1, true))
        return SOLIN_FILE_INVALID;

    char *buffer = (void *)address;
    size_t cursor = length;
    buffer[cursor] = 0;
    for (unsigned slot = current->cwd; slot != ROOT_SLOT; slot = store_parent(slot)) {
        size_t bytes = strlen(files[slot].name);
        cursor -= bytes;
        memcpy(buffer + cursor, files[slot].name, bytes);
        buffer[--cursor] = '/';
    }
    if (current->cwd == ROOT_SLOT)
        buffer[0] = '/';
    return length;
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

static long spawn_program(unsigned slot, unsigned argc, const char *const argv[],
                          const struct solin_spawn_options *options)
{
    if (slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (store_directory(slot))
        return SOLIN_FILE_IS_DIRECTORY;
    unsigned size = store_program_size(slot);
    if (!size)
        return SOLIN_PROCESS_NOT_EXECUTABLE;

    struct process *process = NULL;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        if (!processes[i].pid) {
            process = &processes[i];
            break;
        }
    }
    if (!process)
        return SOLIN_PROCESS_FULL;

    if (!store_read_program(slot, image))
        return SOLIN_FILE_IO;
    struct program program;
    if (!program_parse(image, size, &program))
        return SOLIN_FILE_BAD_EXECUTABLE;

    memset(process->tables->app, 0, sizeof(process->tables->app));
    process->context = (struct user_context){.pc = program.entry, .pstate = 0x340};
    load_segment(process, SOLIN_USER_TEXT, &program.text, true);
    load_segment(process, SOLIN_USER_DATA, &program.data, false);
    map_pages(process, SOLIN_USER_STACK, SOLIN_STACK_SIZE, false);
    if (program.legacy_stack)
        map_pages(process, LEGACY_STACK_BASE, LEGACY_STACK_SIZE, false);
    if (!load_arguments(process, argc, argv))
        return SOLIN_PROCESS_ARGUMENTS;

    if (current) {
        const int stdio[] = {options->input_fd, options->output_fd, options->error_fd};
        if (!fd_inherit(&process->descriptors, &current->descriptors, stdio))
            return SOLIN_PROCESS_DESCRIPTORS;
    } else {
        fd_init_stdio(&process->descriptors, true);
    }

    /* Ensure instructions are visible at the EL0 alias after copying. */
    arch_sync_instructions();
    process->heap_used = 0;
    process->socket_deadline = 0;
    process->ping = (struct ipv4_ping_state){0};
    process->heap_mapped = 0;
    process->legacy_written = 0;
    process->blocked = false;
    process->exited = false;
    process->terminal_raw = false;
    process->boot_shell = false;
    process->cwd = current ? current->cwd : ROOT_SLOT;
    process->parent = current ? current->pid : 0;
    process->pid = next_pid++;
    process->group = options->group ? options->group : process->pid;
    process->group_owner = process->parent;
    if (options->flags & SOLIN_SPAWN_SAME_GROUP)
        process->group_owner = current->group_owner;
    memcpy(process->name, store_files()[slot].name, sizeof(process->name));
    return process->pid;
}

static long process_spawn(uintptr_t name, unsigned long argc, uintptr_t addresses,
                          uintptr_t settings)
{
    struct path path;
    long result = user_path(name, false, &path);
    if (result < 0)
        return result;
    if (argc > SOLIN_ARG_MAX || (argc && !user_range(addresses, argc * sizeof(uintptr_t), false)))
        return SOLIN_PROCESS_ARGUMENTS;

    struct solin_spawn_options options = {.input_fd = 0, .output_fd = 1, .error_fd = 2};
    if (settings) {
        if (!user_range(settings, sizeof(options), false))
            return SOLIN_PROCESS_ARGUMENTS;
        memcpy(&options, (const void *)settings, sizeof(options));
    }
    if (options.flags & ~(SOLIN_SPAWN_FOREGROUND | SOLIN_SPAWN_SAME_GROUP))
        return SOLIN_PROCESS_GROUP;
    if (options.flags & SOLIN_SPAWN_SAME_GROUP) {
        if (options.group || (options.flags & SOLIN_SPAWN_FOREGROUND))
            return SOLIN_PROCESS_GROUP;
        options.group = current->group;
    } else if (options.group && (options.group == current->group ||
                                !child_group(current, options.group))) {
        return SOLIN_PROCESS_GROUP;
    }
    if ((options.flags & SOLIN_SPAWN_FOREGROUND) && !can_select_foreground())
        return SOLIN_PROCESS_GROUP;

    uintptr_t sources[SOLIN_ARG_MAX];
    const char *argv[SOLIN_ARG_MAX];
    char arguments[SOLIN_PAGE_SIZE];
    if (argc)
        memcpy(sources, (const void *)addresses, argc * sizeof(sources[0]));
    size_t cursor = 0;
    for (unsigned i = 0; i < argc; ++i) {
        uintptr_t source = sources[i];
        argv[i] = arguments + cursor;
        for (;;) {
            if (cursor == sizeof(arguments) || !user_range(source, 1, false))
                return SOLIN_PROCESS_ARGUMENTS;
            char byte = *(const char *)source++;
            arguments[cursor++] = byte;
            if (!byte)
                break;
        }
    }

    result = spawn_program(path.slot, argc, argv, &options);
    if (result > 0 && (options.flags & SOLIN_SPAWN_FOREGROUND)) {
        select_foreground(options.group ? options.group : (uint64_t)result);
        struct path shell;
        if (current->pid == 1 && !store_lookup("/bin/sh", false, &shell) && shell.slot == path.slot)
            find_process(result)->boot_shell = true;
    }
    return result;
}

static long legacy_write(uintptr_t address, size_t count)
{
    if (!user_range(address, count, false))
        return SOLIN_FILE_INVALID;
    long result;
    do {
        size_t written = current->legacy_written;
        result = fd_write(&current->descriptors, 1, (const void *)(address + written), count - written);
        if (result > 0)
            current->legacy_written += result;
    } while (result > 0 && current->legacy_written < count);
    if (result == SOLIN_FD_BLOCKED)
        return result;
    if (current->legacy_written)
        result = current->legacy_written;
    current->legacy_written = 0;
    return result;
}

static long dispatch(const struct user_context *frame)
{
    unsigned long call = frame->x[8];
    uintptr_t a0 = frame->x[0], a1 = frame->x[1], a2 = frame->x[2], a3 = frame->x[3];

    switch (call) {
    case SOLIN_SYS_NETDEV_STATS: {
        struct solin_netdev_stats stats;
        if (!user_range(a0, sizeof(stats), true))
            return SOLIN_NET_INVALID;
        netdev_stats(&stats);
        memcpy((void *)a0, &stats, sizeof(stats));
        return 0;
    }
    case SOLIN_SYS_ETHER_HELLO_SEND:
        return ether_hello_send();
    case SOLIN_SYS_ETHER_HELLO_RECEIVE:
        if (a1 < SOLIN_ETHER_HELLO_SIZE || !user_range(a0, SOLIN_ETHER_HELLO_SIZE, true))
            return SOLIN_NET_INVALID;
        return ether_hello_receive((char *)a0, SOLIN_ETHER_HELLO_SIZE);
    case SOLIN_SYS_IPV4_CONFIGURE:
        if (a0 > UINT32_MAX || a1 > UINT32_MAX || a2 > UINT32_MAX)
            return SOLIN_NET_INVALID;
        return ipv4_configure(a0, a1, a2);
    case SOLIN_SYS_IPV4_STATUS: {
        struct solin_ipv4_config config;
        if (!user_range(a0, sizeof(config), true))
            return SOLIN_NET_INVALID;
        ipv4_status(&config);
        memcpy((void *)a0, &config, sizeof(config));
        return 0;
    }
    case SOLIN_SYS_IPV4_PING: {
        if (a0 > UINT32_MAX || a1 > SOLIN_PING_MAX_MS)
            return SOLIN_NET_INVALID;
        int result = ipv4_ping_step(a0, a1, &current->ping);
        return result == SOLIN_NET_AGAIN ? SOLIN_FD_BLOCKED : result;
    }
    case SOLIN_SYS_DHCP_CLIENT_PID:
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            const struct process *p = &processes[i];
            if (p->pid && !p->exited && fd_has_dhcp_client(&p->descriptors))
                return p->pid;
        }
        return 0;
    case SOLIN_SYS_RECVFROM_TIMEOUT: {
        if (frame->x[4] > UINT32_MAX)
            return SOLIN_NET_INVALID;
        long result = fd_socket_syscall(&current->descriptors, SOLIN_SYS_RECVFROM,
                                        a0, a1, a2, a3, &current->socket_deadline);
        if (result == SOLIN_FD_BLOCKED) {
            uint64_t now = timer_ticks();
            if (!current->socket_deadline)
                current->socket_deadline = now + (frame->x[4] * timer_frequency() + 999) / 1000;
            if (now < current->socket_deadline)
                return SOLIN_FD_BLOCKED;
            result = SOLIN_NET_TIMED_OUT;
        }
        current->socket_deadline = 0;
        return result;
    }
    case SOLIN_SYS_SOCKET:
    case SOLIN_SYS_BIND:
    case SOLIN_SYS_SENDTO:
    case SOLIN_SYS_RECVFROM:
    case SOLIN_SYS_LISTEN:
    case SOLIN_SYS_ACCEPT:
    case SOLIN_SYS_CONNECT:
        return fd_socket_syscall(&current->descriptors, call, a0, a1, a2, a3,
                                 &current->socket_deadline);
    case SOLIN_SYS_EXIT:
        finish(current, a0 & 255);
        return 0;
    case SOLIN_SYS_PS:
        process_report();
        return 0;
    case SOLIN_SYS_WRITE:
        return legacy_write(a0, a1);
    case SOLIN_SYS_CONSOLE_READ:
        return fd_syscall(&current->descriptors, SOLIN_SYS_FD_READ, 0, a0, a1,
                          process_terminal_foreground());
    case SOLIN_SYS_FD_OPEN:
    case SOLIN_SYS_FD_READ:
    case SOLIN_SYS_FD_WRITE:
    case SOLIN_SYS_FD_CLOSE:
    case SOLIN_SYS_FD_PIPE:
    case SOLIN_SYS_FD_ISATTY:
        return fd_syscall(&current->descriptors, call, a0, a1, a2, process_terminal_foreground());
    case SOLIN_SYS_ALLOC:
        return user_allocate(a0);
    case SOLIN_SYS_FILE_READ:
    case SOLIN_SYS_FILE_WRITE:
    case SOLIN_SYS_DIR_ENTRY:
    case SOLIN_SYS_RENAME:
    case SOLIN_SYS_RENAME_IF:
    case SOLIN_SYS_FS_CHECK:
    case SOLIN_SYS_FILE_STAT:
    case SOLIN_SYS_MKDIR:
    case SOLIN_SYS_REMOVE:
    case SOLIN_SYS_TOUCH:
    case SOLIN_SYS_PKG_INSTALL:
    case SOLIN_SYS_PKG_REMOVE:
    case SOLIN_SYS_PKG_LIST:
    case SOLIN_SYS_PKG_INSTALL_BATCH:
    case SOLIN_SYS_PKG_REMOVE_CHECKED:
        return file_syscall(call, a0, a1, a2, a3, image);
    case SOLIN_SYS_SPAWN:
        return process_spawn(a0, a1, a2, a3);
    case SOLIN_SYS_WAIT:
        return process_wait(a0, a1, a2);
    case SOLIN_SYS_KILL:
        return process_kill(a0);
    case SOLIN_SYS_FOREGROUND:
        return select_foreground(a0);
    case SOLIN_SYS_CHDIR:
        return process_chdir(a0);
    case SOLIN_SYS_GETCWD:
        return process_getcwd(a0, a1);
    case SOLIN_SYS_UPTIME:
        return uptime_seconds();
    case SOLIN_SYS_MEMORY: {
        struct solin_memory_info info;
        if (!user_range(a0, sizeof(info), true))
            return -1;
        memory_info(&info);
        memcpy((void *)a0, &info, sizeof(info));
        return 0;
    }
    case SOLIN_SYS_POWEROFF:
        poweroff();
        return -1;
    case SOLIN_SYS_REBOOT:
        reboot();
        return -1;
    case SOLIN_SYS_PROCESS_INFO:
        return process_info(a0, a1);
    case SOLIN_SYS_KERNEL_INSTALL:
    case SOLIN_SYS_RELEASE_INSTALL: {
        struct path path;
        long result = user_path(a0, false, &path);
        if (result < 0)
            return result;
        if (path.slot == NO_SLOT)
            return SOLIN_FILE_MISSING;
        if (store_directory(path.slot))
            return SOLIN_FILE_IS_DIRECTORY;
        unsigned tools = NO_SLOT;
        if (call == SOLIN_SYS_RELEASE_INSTALL) {
            struct path directory;
            result = user_path(a1, false, &directory);
            if (result < 0)
                return result;
            if (directory.slot == NO_SLOT)
                return SOLIN_FILE_MISSING;
            if (!store_directory(directory.slot))
                return SOLIN_FILE_NOT_DIRECTORY;
            tools = directory.slot;
        }
        return kernel_boot_install(path.slot, tools, image);
    }
    case SOLIN_SYS_SHELL_READY:
        if (current->boot_shell && process_terminal_foreground() &&
            fd_syscall(&current->descriptors, SOLIN_SYS_FD_ISATTY, 0, 0, 0, true) == 1 &&
            fd_syscall(&current->descriptors, SOLIN_SYS_FD_ISATTY, 1, 0, 0, true) == 1)
            kernel_boot_shell_ready(true);
        return 0;
    }
    return -1;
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

    uint64_t syndrome = arch_exception_syndrome();
    if ((syndrome >> 26) != 0x15 || (syndrome & 0xffff) != 0) {
        console_print("Program stopped on a user exception.\n");
        finish(current, -1);
        return false;
    }

    long result = dispatch(frame);
    if (!current->pid || current->exited)
        return false;
    /* A foreground shell started by init has reached its terminal read loop.
       This also works with shells installed by earlier Solin releases. */
    if ((result > 0 || result == SOLIN_FD_BLOCKED) &&
        (frame->x[8] == SOLIN_SYS_CONSOLE_READ ||
         (frame->x[8] == SOLIN_SYS_FD_READ && frame->x[0] == 0)) &&
        current->parent == 1 && !strcmp(current->name, "sh") && process_terminal_foreground() &&
        fd_syscall(&current->descriptors, SOLIN_SYS_FD_ISATTY, 0, 0, 0, true) == 1)
        kernel_boot_shell_ready(false);
    if (result == SOLIN_FD_BLOCKED || result == PROCESS_WAIT_BLOCKED) {
        current->blocked = true;
        current->context = *frame;
        return false;
    }
    frame->x[0] = result;
    return true;
}

static bool blocked_ready(struct process *p)
{
    bool console_input = p->group == foreground_group;
    switch (p->context.x[8]) {
    case SOLIN_SYS_RECVFROM_TIMEOUT:
        return timer_ticks() >= p->socket_deadline ||
               fd_socket_ready(&p->descriptors, p->context.x[0], SOLIN_SYS_RECVFROM);
    case SOLIN_SYS_IPV4_PING:
        return ipv4_ping_ready(&p->ping);
    case SOLIN_SYS_RECVFROM:
    case SOLIN_SYS_ACCEPT:
    case SOLIN_SYS_CONNECT:
        return fd_socket_ready(&p->descriptors, p->context.x[0], p->context.x[8]);
    case SOLIN_SYS_SENDTO:
        /* ARP retries and their timeout are advanced on scheduler passes. */
        return true;
    case SOLIN_SYS_WAIT: {
        bool has_child;
        return wait_child(p, p->context.x[0], &has_child) || !has_child;
    }
    case SOLIN_SYS_WRITE:
        return fd_ready(&p->descriptors, 1, true, console_input);
    case SOLIN_SYS_CONSOLE_READ:
        return fd_ready(&p->descriptors, 0, false, console_input);
    case SOLIN_SYS_FD_READ:
    case SOLIN_SYS_FD_WRITE:
        return fd_ready(&p->descriptors, p->context.x[0],
                        p->context.x[8] == SOLIN_SYS_FD_WRITE, console_input);
    }
    return false;
}

static bool process_step(void)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        unsigned index = (scheduler_next + i) % SOLIN_PROCESS_MAX;
        struct process *process = &processes[index];
        if (!process->pid || process->exited || (process->blocked && !blocked_ready(process)))
            continue;
        current = process;
        arch_switch_tables(process->tables->root);
        if (process->blocked) {
            long result = dispatch(&process->context);
            if (result == SOLIN_FD_BLOCKED || result == PROCESS_WAIT_BLOCKED) {
                arch_switch_tables(kernel_tables.root);
                current = NULL;
                continue;
            }
            process->context.x[0] = result;
            process->blocked = false;
        }
        scheduler_next = (index + 1) % SOLIN_PROCESS_MAX;
        console_rx_irq(console_buffer_ready());
        timer_arm();
        user_resume(&process->context);
        timer_stop();
        arch_switch_tables(kernel_tables.root);
        current = NULL;
        return true;
    }
    return false;
}

static bool timed_receive_pending(void)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i)
        if (processes[i].blocked && processes[i].context.x[8] == SOLIN_SYS_RECVFROM_TIMEOUT)
            return true;
    return false;
}

void process_boot(void)
{
    static const char *const argv[] = {"/bin/init"};
    struct solin_spawn_options options = {0};
    struct path path;
    const char *error = store_lookup(argv[0], false, &path);
    if (error || spawn_program(path.slot, 1, argv, &options) != 1) {
        console_print("Cannot start /bin/init.\n");
        kernel_boot_shell_lost();
        console_rx_irq(false);
        for (;;)
            console_wait();
    }

    foreground_group = 1;
    for (;;) {
        netdev_poll();
        ipv4_poll_local();
        tcp_poll();
        service_console();
        if (!process_step()) {
            bool rx = console_buffer_ready();
            console_rx_irq(rx);
            if (!rx || netdev_present() || timed_receive_pending())
                timer_arm();
            console_wait();
            timer_stop();
        }
    }
}
