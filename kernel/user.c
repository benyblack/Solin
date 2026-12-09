#include "arch.h"
#include "display.h"
#include "gpu_stream.h"
#include "window.h"
#include "window_abi.h"
#include "audio.h"
#include "audio_abi.h"
#include "gui_input.h"
#include "gui_abi.h"
#include "netdev.h"
#include "tcp.h"
#include "udp.h"
#include "ipv4.h"
#include "solin.h"
#include "fd.h"
#include "fd_abi.h"
#include "file_syscalls.h"
#include "kernel_boot.h"
#include "linux_abi.h"
#include "linux_files.h"
#include "linux_terminal.h"
#include "pty.h"
#include "procfs.h"
#include "rng.h"
#include "program.h"
#include "store.h"
#include "user_abi.h"
#include <string.h>

/* ARM64 stage 1 descriptors, using Normal write-back RAM for both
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

#define BLOCK_SIZE SOLIN_PROGRAM_WINDOW_SIZE
#define REGION_SIZE (512 * BLOCK_SIZE)
#define LINUX_STACK_SIZE (512 * 1024ul)
enum {
    SCRIPT_DEPTH_MAX = 4,
    SCRIPT_LINE_MAX = 256,
    EXEC_ARG_MAX = SOLIN_ARG_MAX + 2 * SCRIPT_DEPTH_MAX,
    LINUX_GROUPS_MAX = 32,
};
#if SOLIN_RAM_MIB >= 1536
#define LINUX_WINDOW_SIZE (62 * BLOCK_SIZE)
#define LINUX_MAX_WINDOW_SIZE (3 * LINUX_WINDOW_SIZE)
#define TABLES_SIZE (10 * BLOCK_SIZE)
#elif SOLIN_RAM_MIB >= 1024
#define LINUX_WINDOW_SIZE (44 * BLOCK_SIZE)
#define TABLES_SIZE (3 * BLOCK_SIZE)
#elif SOLIN_RAM_MIB >= 768
#define LINUX_WINDOW_SIZE (32 * BLOCK_SIZE)
#define TABLES_SIZE (2 * BLOCK_SIZE)
#elif SOLIN_RAM_MIB >= 384
#define LINUX_WINDOW_SIZE (16 * BLOCK_SIZE)
#define TABLES_SIZE (2 * BLOCK_SIZE)
#else
#define LINUX_WINDOW_SIZE (4 * BLOCK_SIZE)
#define TABLES_SIZE BLOCK_SIZE
#endif
#ifndef LINUX_MAX_WINDOW_SIZE
#define LINUX_MAX_WINDOW_SIZE LINUX_WINDOW_SIZE
#endif
#define LINUX_LARGE_PIE_BASE (4 * REGION_SIZE)
#define LINUX_MMAP_OFFSET (2 * BLOCK_SIZE)
#define RAM_BASE 0x40000000ul
#define TABLES_BASE 0x40800000ul
#define POOL_BASE (TABLES_BASE + TABLES_SIZE)
#define SECONDARY_STACK_BYTES (16 * 1024ul)
#define SECONDARY_STACK_TOP (POOL_BASE - PROGRAM_MAX)
#if SOLIN_RAM_MIB >= 384
#define FULL_BACKINGS 10
/* Linux threads share their address space with the process that owns it. */
#define NATIVE_BACKINGS (SOLIN_ADDRESS_SPACE_MAX - FULL_BACKINGS)
/* Reserve space for compact native images and compositor staging separately
   so larger Linux images do not take space from the display. */
#define DESKTOP_POOL_SIZE (SOLIN_RAM_MIB >= 768 ? 32 * BLOCK_SIZE : LINUX_WINDOW_SIZE)
#else
#define FULL_BACKINGS 11
#define NATIVE_BACKINGS 0
#define DESKTOP_POOL_SIZE 0
#endif
#define PROCESS_POOL_SIZE (FULL_BACKINGS * LINUX_WINDOW_SIZE + DESKTOP_POOL_SIZE)
#define NATIVE_POOL_BASE (POOL_BASE + FULL_BACKINGS * LINUX_WINDOW_SIZE)
#define PROCESS_BACKING_END (NATIVE_POOL_BASE + NATIVE_BACKINGS * BLOCK_SIZE)
#define IMAGE_STAGING_BASE (POOL_BASE + PROCESS_POOL_SIZE)
#if SOLIN_RAM_MIB >= 384
#define WINDOW_STAGING_BASE (PROCESS_BACKING_END + SOLIN_USER_ARENA_SIZE)
_Static_assert(WINDOW_STAGING_BASE <= IMAGE_STAGING_BASE, "desktop arena fits in the process pool");
#endif
#define IMAGE_STAGING_SIZE (2 * FILE_MAX)
#define DISPLAY_BASE (IMAGE_STAGING_BASE + IMAGE_STAGING_SIZE)
#define RAM_END (RAM_BASE + SOLIN_RAM_MIB * 1024ul * 1024)
#define KERNEL_RAM_LIMIT (RAM_BASE + 2 * REGION_SIZE)
#define MAPPED_RAM_END (RAM_END < KERNEL_RAM_LIMIT ? RAM_END : KERNEL_RAM_LIMIT)
#if SOLIN_RAM_MIB >= 400 && SOLIN_RAM_MIB <= 2048
#define GPU_MAILBOX_BASE (RAM_END - GPU_MAILBOX_BYTES)
#define GRAPHICS_LIMIT (GPU_MAILBOX_BASE & ~(BLOCK_SIZE - 1))
#else
#define GRAPHICS_LIMIT MAPPED_RAM_END
#endif
static size_t display_backing_size;
#define LEGACY_STACK_BASE (SOLIN_USER_TEXT + 4 * SOLIN_PAGE_SIZE)
#define LEGACY_STACK_SIZE (4 * SOLIN_PAGE_SIZE)

_Static_assert(DISPLAY_BASE <= GRAPHICS_LIMIT,
               "RAM configuration is too small for the process pool");
_Static_assert(IMAGE_STAGING_SIZE % BLOCK_SIZE == 0, "staging buffer spans whole RAM blocks");
_Static_assert(KERNEL_RAM_LIMIT <= SOLIN_USER_ARENA,
               "the native graphics arena must not replace kernel RAM mappings");
_Static_assert(LINUX_LARGE_PIE_BASE >= SOLIN_USER_ARENA + SOLIN_USER_ARENA_SIZE &&
               LINUX_MAX_WINDOW_SIZE <= REGION_SIZE,
               "the large PIE window must have a separate translation region");
/* Linux processes share the kernel's low device mappings outside their user window. */
_Static_assert(SOLIN_LINUX_PIE_BASE + LINUX_WINDOW_SIZE <= 0x08000000ul &&
               SOLIN_LINUX_LLD_BASE + LINUX_WINDOW_SIZE <= 0x08000000ul &&
               SOLIN_LINUX_GNU_BASE + LINUX_WINDOW_SIZE <= 0x08000000ul,
               "Linux window must end before the GIC device block");

struct address_space {
    uint64_t root[512], regions[512], app[LINUX_MAX_WINDOW_SIZE / SOLIN_PAGE_SIZE];
};

enum {
    TCP_BUFFER_ROOM = (TABLES_SIZE - SOLIN_PROCESS_MAX * sizeof(struct address_space) -
                       PROGRAM_MAX - SECONDARY_STACK_BYTES) / TCP_SOCKET_COUNT,
    TCP_SEND_BYTES = TCP_BUFFER_ROOM >= TCP_RECEIVE_MAX + TCP_SEND_MAX ? TCP_SEND_MAX : 8 * 1024,
    TCP_RECEIVE_ROOM = TCP_BUFFER_ROOM - TCP_SEND_BYTES,
    TCP_RECEIVE_BYTES = TCP_RECEIVE_ROOM >= TCP_RECEIVE_MAX ? TCP_RECEIVE_MAX :
                        TCP_RECEIVE_ROOM >= 32 * 1024 ? 32 * 1024 : 16 * 1024,
};
#define TCP_RECEIVE_BASE (SECONDARY_STACK_TOP - SECONDARY_STACK_BYTES - TCP_SOCKET_COUNT * TCP_RECEIVE_BYTES)
#define TCP_SEND_BASE (TCP_RECEIVE_BASE - TCP_SOCKET_COUNT * TCP_SEND_BYTES)

/* This layout is also used by the exception vectors in user_entry.S. */
struct user_context {
    uint64_t x[31], sp, pc, pstate, tpidr, tpidrro;
    uint64_t simd[64], fpcr, fpsr;
};

_Static_assert(sizeof(struct user_context) == 816 && offsetof(struct user_context, simd) == 288 &&
               offsetof(struct user_context, fpcr) == 800,
               "assembly context layout");

enum service_request_state {
    SERVICE_REQUEST_NONE, SERVICE_REQUEST_QUEUED, SERVICE_REQUEST_IN_FLIGHT, SERVICE_REQUEST_REPLIED
};
enum {
    LINUX_SIGHUP = 1, LINUX_SIGINT = 2, LINUX_SIGKILL = 9, LINUX_SIGPIPE = 13, LINUX_SIGALRM = 14,
    LINUX_SIGCHLD = 17,
    LINUX_SIGCONT = 18, LINUX_SIGSTOP = 19, LINUX_SIGTSTP = 20, LINUX_SIGTTIN = 21,
    LINUX_SIGTTOU = 22, LINUX_SIGURG = 23, LINUX_SIGWINCH = 28,
};
enum {
    LINUX_SA_NOCLDSTOP = 1, LINUX_SA_SIGINFO = 4, LINUX_SA_RESTORER = 0x04000000,
    LINUX_SA_RESTART = 0x10000000,
};
#define SIGNAL_BIT(n) (1ul << ((n) - 1))
#define UNBLOCKABLE (SIGNAL_BIT(LINUX_SIGKILL) | SIGNAL_BIT(LINUX_SIGSTOP))
#define STOP_SIGNALS (SIGNAL_BIT(LINUX_SIGSTOP) | SIGNAL_BIT(LINUX_SIGTSTP) | \
                      SIGNAL_BIT(LINUX_SIGTTIN) | SIGNAL_BIT(LINUX_SIGTTOU))
enum { LINUX_WNOHANG = 1, LINUX_WUNTRACED = 2, LINUX_WCONTINUED = 8 };

struct linux_pollfd {
    int32_t fd;
    uint16_t events, revents;
};
_Static_assert(sizeof(struct linux_pollfd) == 8, "Linux pollfd ABI");

struct linux_wait {
    uint64_t deadline, signal_mask;
    uintptr_t futex_address;
    uint32_t futex_mask;
    bool futex_woken;
    struct linux_pollfd fds[SOLIN_FD_MAX];
    uint64_t select_sets[3];
    bool active;
};

struct supplementary_groups {
    unsigned count;
    uint32_t ids[LINUX_GROUPS_MAX];
};

struct process_ids {
    uint32_t real, effective, saved;
};

struct process {
    struct user_context context;
    struct fd_table descriptors;
    uintptr_t backing, memory_base;
    size_t backing_size;
    struct address_space *tables;
    struct process *vfork_parent, *vfork_child, *thread_leader;
    unsigned worker_count;
    bool leader_exited;
    enum program_abi abi;
    uint64_t pid, parent, group, group_owner, session;
    uint64_t terminal_id, pty_deadline, hungup_group;
    uint64_t started_ms, user_ticks, system_ticks;
    uint64_t voluntary_switches, involuntary_switches;
    uintptr_t argv_start;
    size_t argv_size;
    size_t heap_used, heap_mapped, legacy_written;
    uintptr_t linux_brk_start, linux_brk, linux_mmap_start, linux_mmap_scan;
    struct ipv4_ping_state ping;
    uint64_t socket_deadline, alarm_deadline, alarm_interval, delay_deadline;
    uint64_t service_root, service_deadline;
    uint64_t linux_signal_mask, linux_pending_signals, linux_wait_signal, linux_sigactions[64][4];
    struct linux_wait linux_wait;
    uintptr_t clear_tid;
    struct user_context signal_return;
    uint64_t signal_return_mask;
    int32_t signal_child_pid, signal_child_code, signal_child_status;
    bool in_signal_handler;
    bool linux_execed;
    unsigned stop_signal, wait_event;
    unsigned cwd, executable, umask;
    struct process_ids uid, gid;
    struct supplementary_groups supplementary_groups;
    bool blocked, exited, terminal_raw, boot_shell;
    bool exit_pending, reap_on_exit;
    bool service_daemon;
    enum service_request_state service_request;
    int status;
    unsigned termination_signal;
    char name[NAME_SIZE];
};

static _Alignas(SOLIN_PAGE_SIZE) struct {
    uint64_t root[512], regions[512], upper_ram[512];
} kernel_tables;
/* The bootloader relinquishes this RAM before the kernel sets up its MMU. */
static struct address_space *const process_tables = (void *)TABLES_BASE;
/* File and kernel-install scratch occupy the end of the page-table region. */
static uint8_t *const image = (void *)(POOL_BASE - PROGRAM_MAX);
_Static_assert(TABLES_BASE + SOLIN_PROCESS_MAX * sizeof(struct address_space) <= TCP_SEND_BASE,
               "page tables, TCP buffers, CPU stack and file scratch must fit");
static struct process processes[SOLIN_PROCESS_MAX];
struct cpu_state {
    struct process *task;
    uint64_t started_at, resumed_at, user_ticks, idle_ticks;
};

static struct cpu_state cpus[SOLIN_CPU_MAX];
static unsigned cpu_count = 1;
static unsigned kernel_lock;
static bool secondary_started;

static void lock_kernel(void)
{
    if (secondary_started)
        arch_lock(&kernel_lock);
}

static void unlock_kernel(void)
{
    if (secondary_started)
        arch_unlock(&kernel_lock);
}

static struct cpu_state *cpu_local(void)
{
    return arch_cpu_local();
}

#define current (cpu_local()->task)

unsigned process_cpu_count(void)
{
    return cpu_count;
}

/* Serialize threads in an address space, including vfork borrowers. Different
   address spaces can execute together. A local TLB flush on every switch keeps
   mapping changes and backing reuse visible when an address space migrates. */
static bool running_elsewhere(const struct process *process)
{
    struct cpu_state *local = cpu_local();
    for (unsigned i = 0; i < cpu_count; ++i)
        if (&cpus[i] != local && cpus[i].task && cpus[i].task->tables == process->tables)
            return true;
    return false;
}

static struct process *arena_owner;
static size_t arena_bytes;
#if SOLIN_RAM_MIB >= 384
static _Alignas(SOLIN_PAGE_SIZE) uint64_t arena_table[512];
#endif
static unsigned scheduler_next;
static uint64_t next_pid = 1, foreground_group, foreground_owner;
static uint64_t boot_time;
static uint64_t load_deadline_ms = 5000, load_average[3];
static uint64_t service_manager, service_lease_owner;
static bool service_lease_confirmed;
static char service_lease_name[SOLIN_SERVICE_NAME_SIZE];
static bool service_manager_ready;
static unsigned service_process_limit;

extern char exception_vectors[];
extern void user_resume(const struct user_context *context);

static void user_enable_translation(void)
{
    /* 39-bit TTBR0, 4 KiB granule, TTBR1 walks disabled. The table walks
       and both RAM aliases are cacheable. MMIO stays Device-nGnRnE. */
    uint64_t tcr = 25ul | (1ul << 8) | (1ul << 10) | (3ul << 12) | (1ul << 23);
    uint64_t control = arch_configure_translation(exception_vectors, 0xff00ul, tcr);
    arch_switch_tables(kernel_tables.root);
    arch_enable_translation(control | (1ul << 12) | (1ul << 2) | 1ul);
}

void user_init(void)
{
    arch_set_cpu_local(&cpus[0]);
    const uint64_t normal_ram = NORMAL | INNER_SHAREABLE | ACCESSED;
    kernel_tables.root[0] = BLOCK | ACCESSED | PRIV_XN | USER_XN;
    kernel_tables.root[1] = (uintptr_t)kernel_tables.regions | TABLE_OR_PAGE;
    if (MAPPED_RAM_END > RAM_BASE + REGION_SIZE)
        kernel_tables.root[2] = (uintptr_t)kernel_tables.upper_ram | TABLE_OR_PAGE;
    kernel_tables.regions[0] = RAM_BASE | BLOCK | normal_ram | USER_XN;

    /* The second RAM block is the native process window. Kernel data and backing memory
       live above it and remain privileged in every address space. */
    uintptr_t mapped_end = GRAPHICS_LIMIT & ~(BLOCK_SIZE - 1);
#ifdef GPU_MAILBOX_BASE
    mapped_end = RAM_END;
#endif
    for (uintptr_t address = RAM_BASE + 2 * BLOCK_SIZE;
         address < mapped_end; address += BLOCK_SIZE) {
        size_t block = (address - RAM_BASE) / BLOCK_SIZE;
        uint64_t *entry = block < 512 ? &kernel_tables.regions[block] : &kernel_tables.upper_ram[block - 512];
        *entry = address | BLOCK | normal_ram | PRIV_XN | USER_XN;
    }
#ifdef GPU_MAILBOX_BASE
    gpu_stream_init(GPU_MAILBOX_BASE);
#endif

    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i)
        processes[i].tables = &process_tables[i];

    user_enable_translation();
    tcp_init_buffers((void *)TCP_RECEIVE_BASE, TCP_RECEIVE_BYTES, (void *)TCP_SEND_BASE, TCP_SEND_BYTES);
}

void *user_display_backing(size_t bytes)
{
    if (!bytes || bytes > (GRAPHICS_LIMIT - DISPLAY_BASE) / BLOCK_SIZE * BLOCK_SIZE)
        return NULL;
    display_backing_size = bytes;
    return (void *)DISPLAY_BASE;
}

void *user_window_backing(size_t *bytes)
{
    *bytes = (GRAPHICS_LIMIT - DISPLAY_BASE) / BLOCK_SIZE * BLOCK_SIZE - display_backing_size;
    return (void *)(DISPLAY_BASE + display_backing_size);
}

void *user_window_staging(size_t *bytes)
{
    if (!current || current->abi == PROGRAM_LINUX)
        return NULL;
#if SOLIN_RAM_MIB >= 384
    *bytes = IMAGE_STAGING_BASE - WINDOW_STAGING_BASE;
    return (void *)WINDOW_STAGING_BASE;
#else
    *bytes = LINUX_WINDOW_SIZE - BLOCK_SIZE;
    return (void *)(current->backing + BLOCK_SIZE);
#endif
}

static size_t process_backing_bytes(void)
{
#if SOLIN_RAM_MIB >= 384
    return PROCESS_BACKING_END - POOL_BASE;
#else
    return PROCESS_POOL_SIZE - window_staging_capacity();
#endif
}

size_t process_memory_reserved(void)
{
    return TABLES_SIZE + process_backing_bytes() + IMAGE_STAGING_SIZE + arena_bytes +
           display_backing_size + window_memory_reserved() +
           gpu_stream_reserved();
}

static struct process *linux_process(struct process *task)
{
    return task->thread_leader ? task->thread_leader : task;
}

uint32_t process_user_id(bool effective)
{
    struct process_ids ids = current ? linux_process(current)->uid : (struct process_ids){0};
    return effective ? ids.effective : ids.real;
}

uint32_t process_group_id(bool effective)
{
    struct process_ids ids = current ? linux_process(current)->gid : (struct process_ids){0};
    return effective ? ids.effective : ids.real;
}

bool process_in_group(uint32_t gid, bool effective)
{
    if (gid == process_group_id(effective))
        return true;
    if (current) {
        const struct supplementary_groups *list = &linux_process(current)->supplementary_groups;
        for (unsigned i = 0; i < list->count; ++i)
            if (gid == list->ids[i])
                return true;
    }
    return false;
}

bool process_mode_access(unsigned mode, uint32_t owner, uint32_t group,
                         unsigned mask, bool effective)
{
    uint32_t uid = process_user_id(effective);
    if (!uid)
        return true;
    unsigned shift = uid == owner ? 6 : process_in_group(group, effective) ? 3 : 0;
    return ((mode >> shift) & mask) == mask;
}

static struct process *linux_memory_process(struct process *task)
{
    return linux_process(task->vfork_parent ? task->vfork_parent : task);
}

static size_t linux_window_size(uintptr_t base)
{
    return base == LINUX_LARGE_PIE_BASE ? LINUX_MAX_WINDOW_SIZE : LINUX_WINDOW_SIZE;
}

static uintptr_t free_backing(uintptr_t start, uintptr_t end, size_t stride, size_t size)
{
    for (uintptr_t base = start; base <= end && size <= end - base; base += stride) {
        unsigned i = 0;
        for (; i < SOLIN_PROCESS_MAX; ++i) {
            const struct process *p = &processes[i];
            if (p->pid && !p->exited && p->backing &&
                p->backing < base + size && base < p->backing + p->backing_size)
                break;
        }
        if (i == SOLIN_PROCESS_MAX)
            return base;
    }
    return 0;
}

static uintptr_t allocate_backing(enum program_abi abi, size_t size)
{
    if (abi == PROGRAM_SOLIN) {
        uintptr_t native = free_backing(NATIVE_POOL_BASE, PROCESS_BACKING_END, BLOCK_SIZE, BLOCK_SIZE);
        if (native)
            return native;
    }
    return free_backing(POOL_BASE, NATIVE_POOL_BASE, LINUX_WINDOW_SIZE, size);
}

static void release_borrowed_memory(struct process *task)
{
    size_t slot = task - processes;
    task->tables = &process_tables[slot];
    task->backing = 0;
    task->backing_size = 0;
}

static void release_vfork_memory(struct process *child)
{
    struct process *parent = child->vfork_parent;
    if (!parent)
        return;

    parent->vfork_child = NULL;
    if (!parent->exited) {
        parent->context.x[0] = child->pid;
        parent->blocked = false;
    }

    release_borrowed_memory(child);
    child->vfork_parent = NULL;
}

static void reset_process_tables(struct process *process, enum program_abi abi, uintptr_t base)
{
    struct address_space *tables = process->tables;
    process->abi = abi;
    process->memory_base = base;
    memcpy(tables->root, kernel_tables.root, sizeof(tables->root));
    size_t window = abi == PROGRAM_LINUX ? linux_window_size(base) : BLOCK_SIZE;
    memset(tables->app, 0, window / SOLIN_PAGE_SIZE * sizeof(*tables->app));
    if (abi == PROGRAM_LINUX) {
        size_t region = base / REGION_SIZE;
        tables->root[region] = (uintptr_t)tables->regions | TABLE_OR_PAGE;
        if (region) {
            memset(tables->regions, 0, sizeof(tables->regions));
        } else {
            /* Keep the privileged device mappings outside a low Linux window. */
            for (size_t i = 0; i < sizeof(tables->regions) / sizeof(tables->regions[0]); ++i)
                tables->regions[i] = (i * BLOCK_SIZE) | BLOCK | ACCESSED | PRIV_XN | USER_XN;
        }
        for (size_t offset = 0; offset < window; offset += BLOCK_SIZE)
            tables->regions[(base % REGION_SIZE + offset) / BLOCK_SIZE] =
                (uintptr_t)&tables->app[offset / SOLIN_PAGE_SIZE] | TABLE_OR_PAGE;
    } else {
        memcpy(tables->regions, kernel_tables.regions, sizeof(tables->regions));
        tables->root[1] = (uintptr_t)tables->regions | TABLE_OR_PAGE;
        tables->regions[1] = (uintptr_t)tables->app | TABLE_OR_PAGE;
    }
}

static void *backing_address(const struct process *process, uintptr_t address)
{
    if (process == arena_owner && address >= SOLIN_USER_ARENA &&
        address - SOLIN_USER_ARENA < arena_bytes)
        return (void *)(PROCESS_BACKING_END + (address - SOLIN_USER_ARENA));
    return (void *)(process->backing + (address - process->memory_base));
}

static size_t round_pages(size_t bytes)
{
    return (bytes + SOLIN_PAGE_SIZE - 1) & ~(SOLIN_PAGE_SIZE - 1ul);
}

static uint64_t *page_descriptor(const struct process *process, uintptr_t address)
{
    return &process->tables->app[(address - process->memory_base) / SOLIN_PAGE_SIZE];
}

static void protect_pages(struct process *process, uintptr_t start, size_t bytes,
                          bool accessible, bool writable, bool executable)
{
    uint64_t flags = NORMAL | INNER_SHAREABLE | ACCESSED | TABLE_OR_PAGE | PRIV_XN;
    if (accessible)
        flags |= USER;
    if (!writable)
        flags |= READ_ONLY;
    if (!executable)
        flags |= USER_XN;
    for (size_t offset = 0; offset < bytes; offset += SOLIN_PAGE_SIZE) {
        uintptr_t va = start + offset;
        *page_descriptor(process, va) = (uintptr_t)backing_address(process, va) | flags;
    }
}

static void map_pages(struct process *process, uintptr_t start, size_t bytes, bool writable, bool executable)
{
    memset(backing_address(process, start), 0, bytes);
    protect_pages(process, start, bytes, true, writable, executable);
}

static void copy_process_memory(struct process *child, const struct process *parent)
{
    reset_process_tables(child, parent->abi, parent->memory_base);
    child->heap_used = parent->heap_used;
    child->heap_mapped = parent->heap_mapped;
    child->linux_brk_start = parent->linux_brk_start;
    child->linux_brk = parent->linux_brk;
    child->linux_mmap_start = parent->linux_mmap_start;
    child->linux_mmap_scan = parent->linux_mmap_scan;
    const uint64_t attributes = (SOLIN_PAGE_SIZE - 1ul) | PRIV_XN | USER_XN;
    uintptr_t address = parent->memory_base;
    size_t bytes = parent->abi == PROGRAM_LINUX ? linux_window_size(address) : BLOCK_SIZE;
    for (size_t offset = 0; offset < bytes; offset += SOLIN_PAGE_SIZE) {
        uintptr_t va = address + offset;
        uint64_t descriptor = *page_descriptor(parent, va);
        if (descriptor) {
            uintptr_t backing = (uintptr_t)backing_address(child, va);
            memcpy((void *)backing, backing_address(parent, va), SOLIN_PAGE_SIZE);
            if (!(descriptor & USER_XN))
                arch_clean_code(backing, SOLIN_PAGE_SIZE);
            *page_descriptor(child, va) = backing | (descriptor & attributes);
        }
    }
    arch_sync_instructions();
}

static bool process_user_range(const struct process *task, uintptr_t address, size_t bytes,
                               bool writable)
{
    if (!bytes)
        return true;
    uintptr_t base = task->memory_base;
    size_t limit = task->abi == PROGRAM_LINUX ? linux_window_size(base) : BLOCK_SIZE;
    size_t page_offset = 0;
    if (task == arena_owner && address >= SOLIN_USER_ARENA) {
        base = SOLIN_USER_ARENA;
        limit = arena_bytes;
        page_offset = BLOCK_SIZE / SOLIN_PAGE_SIZE;
    }
    if (address < base || address - base >= limit || bytes > limit - (address - base))
        return false;

    size_t first = (address - base) / SOLIN_PAGE_SIZE;
    size_t last = (address - base + bytes - 1) / SOLIN_PAGE_SIZE;
    for (size_t page = first; page <= last; ++page) {
        uint64_t descriptor = task->tables->app[page_offset + page];
        if ((descriptor & (TABLE_OR_PAGE | USER)) != (TABLE_OR_PAGE | USER) ||
            (writable && (descriptor & READ_ONLY)))
            return false;
    }
    return true;
}

bool user_range(uintptr_t address, size_t bytes, bool writable)
{
    return current && process_user_range(current, address, bytes, writable);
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
        map_pages(current, SOLIN_USER_HEAP + current->heap_mapped, mapped - current->heap_mapped, true, false);
        current->heap_mapped = mapped;
        arch_invalidate_translations();
    }
    return address;
}

static uintptr_t user_allocate_arena(size_t bytes)
{
#if SOLIN_RAM_MIB >= 384
    if (!bytes || bytes > SOLIN_USER_ARENA_SIZE || arena_owner)
        return 0;
    arena_bytes = round_pages(bytes);
    /* A native image uses only the first 2 MiB of its page table. */
    uint64_t *entries = current->tables->app + BLOCK_SIZE / SOLIN_PAGE_SIZE;
    const uint64_t flags = TABLE_OR_PAGE | NORMAL | INNER_SHAREABLE | ACCESSED | USER | PRIV_XN | USER_XN;
    memset((void *)PROCESS_BACKING_END, 0, arena_bytes);
    memset(arena_table, 0, sizeof(arena_table));
    for (size_t offset = 0; offset < arena_bytes; offset += SOLIN_PAGE_SIZE)
        entries[offset / SOLIN_PAGE_SIZE] = (PROCESS_BACKING_END + offset) | flags;
    for (size_t offset = 0; offset < arena_bytes; offset += BLOCK_SIZE)
        arena_table[offset / BLOCK_SIZE] = (uintptr_t)(entries + offset / SOLIN_PAGE_SIZE) | TABLE_OR_PAGE;
    arena_owner = current;
    current->tables->root[SOLIN_USER_ARENA >> 30] = (uintptr_t)arena_table | TABLE_OR_PAGE;
    arch_invalidate_translations();
    return SOLIN_USER_ARENA;
#else
    (void)bytes;
    return 0;
#endif
}

static void release_arena(struct process *process)
{
    if (arena_owner != process)
        return;
    process->tables->root[SOLIN_USER_ARENA >> 30] = 0;
    arena_owner = NULL;
    arena_bytes = 0;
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

static struct process *available_process(bool supervised)
{
    struct process *available = NULL;
    unsigned service_processes = 0;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *candidate = &processes[i];
        if (candidate->pid && candidate->service_root)
            ++service_processes;
        if (!candidate->pid && !candidate->vfork_child && !available)
            available = candidate;
    }
    return supervised && service_processes >= service_process_limit ? NULL : available;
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
        if (p->pid && p->parent == parent->pid && p->group == group &&
            p->session == parent->session)
            return true;
    }
    return false;
}

static bool process_terminal_foreground(void)
{
    return !current->terminal_id && current->group == foreground_group;
}

static bool process_terminal_input(const struct process *process)
{
    struct pty *terminal = pty_find(process->terminal_id);
    return terminal ? process->group == pty_foreground(terminal) :
           !process->terminal_id && process->group == foreground_group;
}

struct pty *linux_controlling_pty(void)
{
    const struct process *process = linux_process(current);
    struct pty *terminal = pty_find(process->terminal_id);
    return pty_master_open(terminal) && pty_session(terminal) == process->session ? terminal : NULL;
}

void linux_acquire_pty(struct pty *terminal)
{
    struct process *leader = linux_process(current);
    if (!pty_session(terminal) && leader->session == leader->pid && !leader->terminal_id) {
        pty_attach(terminal, leader->session);
        leader->hungup_group = 0;
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            struct process *task = &processes[i];
            if (task->pid && !task->exited && task->session == leader->session)
                task->terminal_id = pty_id(terminal);
        }
    }
}

static bool can_select_foreground(void)
{
    if (current->terminal_id) {
        struct pty *terminal = pty_find(current->terminal_id);
        return pty_master_open(terminal) &&
               (current->group == pty_foreground(terminal) ||
                current->pid == pty_foreground_owner(terminal));
    }
    return process_terminal_foreground() || current->pid == foreground_owner;
}

static void set_foreground(uint64_t group, uint64_t owner)
{
    if (group != foreground_group)
        console_set_termios(NULL);
    foreground_group = group;
    foreground_owner = owner;
}

static void release_foreground(uint64_t group)
{
    if (group != foreground_group || group_active(group))
        return;
    const struct process *owner = find_process(foreground_owner);
    if (!owner || owner->exited)
        owner = find_process(1);
    if (owner && owner->exited)
        owner = NULL;
    set_foreground(owner ? owner->group : 0, owner ? owner->group_owner : 0);
}

static long select_foreground(uint64_t group)
{
    if (!can_select_foreground())
        return -1;
    struct pty *terminal = pty_find(current->terminal_id);
    if (group == 0) {
        current->terminal_raw = true;
        if (terminal) {
            pty_set_foreground(terminal, current->group, current->group_owner);
            pty_native_input(terminal);
        } else {
            set_foreground(current->group, current->group_owner);
        }
    } else {
        if (group == current->group || !child_group(current, group) || !group_active(group))
            return -1;
        if (terminal) {
            pty_set_foreground(terminal, group, current->pid);
            pty_set_termios(terminal, &linux_default_termios);
        } else {
            set_foreground(group, current->pid);
        }
    }
    return 0;
}

static void release_pty_foreground(uint64_t terminal_id, uint64_t group)
{
    struct pty *terminal = pty_find(terminal_id);
    if (!terminal || pty_is_linux(terminal) || pty_foreground(terminal) != group || group_active(group))
        return;
    const struct process *owner = find_process(pty_foreground_owner(terminal));
    if (!owner || owner->exited || owner->terminal_id != terminal_id)
        owner = find_process(pty_session(terminal));
    if (owner && !owner->exited) {
        pty_set_foreground(terminal, owner->group, owner->group_owner);
        if (owner->terminal_raw)
            pty_native_input(terminal);
    } else {
        pty_set_foreground(terminal, 0, 0);
    }
}

static void stop_service_tree(uint64_t root);

/* Threads in this address space cannot run on another CPU between the futex
   value comparison and wait registration. MAP_SHARED is unsupported. */
static unsigned linux_futex_notify(const struct process *owner, uintptr_t address,
                                   unsigned limit, uint32_t mask, uintptr_t destination)
{
    unsigned count = 0;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX && count < limit; ++i) {
        struct process *p = &processes[i];
        struct linux_wait *wait = &p->linux_wait;
        if (p->pid && !p->exited && p->blocked && p->tables == owner->tables &&
            p->context.x[8] == LINUX_SYS_FUTEX && wait->active && !wait->futex_woken &&
            wait->futex_address == address && (wait->futex_mask & mask)) {
            if (destination)
                wait->futex_address = destination;
            else
                wait->futex_woken = true;
            ++count;
        }
    }
    return count;
}

/* musl condition broadcasts move sleeping waiters to the associated mutex. */
static long linux_futex_requeue(uintptr_t address, unsigned wake, unsigned move,
                               uintptr_t destination)
{
    if (address == destination || (destination & 3) || wake > INT32_MAX || move > INT32_MAX)
        return -LINUX_EINVAL;
    if (!user_range(destination, sizeof(uint32_t), false))
        return -LINUX_EFAULT;
    unsigned woken = linux_futex_notify(current, address, wake, UINT32_MAX, 0);
    return woken + linux_futex_notify(current, address, move, UINT32_MAX, destination);
}

static void clear_linux_tid(struct process *task)
{
    uintptr_t address = task->clear_tid;
    if (address && process_user_range(task, address, sizeof(uint32_t), true)) {
        memset(backing_address(task, address), 0, sizeof(uint32_t));
        linux_futex_notify(task, address, 1, UINT32_MAX, 0);
    }
    task->clear_tid = 0;
}

static void finish_process(struct process *process, int status)
{
    release_arena(process);
    gpu_stream_release(process - processes);
    window_process_exit(process->pid);
    audio_reset(process->pid);
    if (process->pid == 1 || process->boot_shell)
        kernel_boot_shell_lost();
    struct process *parent = find_process(process->parent);
    bool auto_reap = false;
    if (parent && parent->abi == PROGRAM_LINUX) {
        uint64_t handler = parent->linux_sigactions[LINUX_SIGCHLD - 1][0];
        auto_reap = handler == 1; /* Explicit SIG_IGN. */
        if (handler > 1) {
            parent->linux_pending_signals |= SIGNAL_BIT(LINUX_SIGCHLD);
            parent->signal_child_pid = process->pid;
            parent->signal_child_code = process->termination_signal ? 2 : 1; /* CLD_KILLED/EXITED. */
            parent->signal_child_status = process->termination_signal ? process->termination_signal :
                                          status & 255;
        }
    }
    clear_linux_tid(process);
    release_vfork_memory(process);
    process->status = status;
    process->exited = true;
    process->blocked = false;
    process->service_request = SERVICE_REQUEST_NONE;
    ipv4_ping_cancel(&process->ping);
    uint64_t terminal_id = process->terminal_id;
    struct pty *terminal = pty_find(terminal_id);
    if (pty_is_linux(terminal) && pty_session(terminal) == process->pid)
        process_pty_hangup(terminal);
    if (process->hungup_group) {
        process_pty_signal(0, process->hungup_group, LINUX_SIGHUP);
        process_pty_signal(0, process->hungup_group, LINUX_SIGCONT);
    }
    fd_close_all(&process->descriptors);

    if (process->pid == service_manager) {
        store_freeze_service(NULL);
        service_manager = 0;
        service_lease_owner = 0;
        service_manager_ready = false;
        stop_service_tree(0);
        store_package_trial_recover();
    }

    struct process *init = find_process(1);
    bool init_alive = init && !init->exited;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *child = &processes[i];
        if (child->pid && child->parent == process->pid) {
            if (child->service_root && service_manager)
                child->parent = service_manager;
            else
                child->parent = init_alive ? 1 : 0;
            if (!child->parent && child->exited)
                child->pid = 0;
        }
    }

    if (terminal_id)
        release_pty_foreground(terminal_id, process->group);
    else
        release_foreground(process->group);
    if (process->reap_on_exit || auto_reap || !process->parent || !find_process(process->parent))
        process->pid = 0;
}

static void finish_linux_worker(struct process *worker)
{
    struct process *leader = worker->thread_leader;
    clear_linux_tid(worker);
    --leader->worker_count;
    release_borrowed_memory(worker);
    worker->thread_leader = NULL;
    worker->pid = 0;
}

static void finish(struct process *task, int status)
{
    struct process *leader = linux_process(task);
    if (task->termination_signal)
        leader->termination_signal = task->termination_signal;
    if (running_elsewhere(leader)) {
        if (!leader->exit_pending) {
            leader->status = status;
            leader->exit_pending = true;
        }
        return;
    }
    leader->exit_pending = false;
    if (leader->worker_count) {
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            struct process *worker = &processes[i];
            if (worker->pid && worker->thread_leader == leader)
                finish_linux_worker(worker);
        }
    }
    finish_process(leader, status);
}

static void linux_exit_thread(struct process *task, int status)
{
    struct process *leader = linux_process(task);
    if (task != leader) {
        finish_linux_worker(task);
        if (leader->leader_exited && !leader->worker_count)
            finish_process(leader, leader->status);
    } else if (leader->worker_count) {
        clear_linux_tid(leader);
        leader->status = status;
        leader->leader_exited = true;
        leader->blocked = true;
    } else {
        finish_process(leader, status);
    }
}

static void stop_service_tree(uint64_t root)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (!p->pid || !p->service_root || (root && p->service_root != root))
            continue;
        if (p->exited) {
            p->pid = 0;
        } else {
            linux_process(p)->reap_on_exit = true;
            finish(p, SOLIN_PROCESS_INTERRUPTED);
        }
    }
}

static void linux_report_job_event(struct process *task, unsigned event, unsigned signal)
{
    task->wait_event = event;
    struct process *parent = find_process(task->parent);
    if (!parent || parent->abi != PROGRAM_LINUX)
        return;
    const uint64_t *action = parent->linux_sigactions[LINUX_SIGCHLD - 1];
    if (action[0] <= 1 || (action[1] & LINUX_SA_NOCLDSTOP))
        return;
    parent->linux_pending_signals |= SIGNAL_BIT(LINUX_SIGCHLD);
    parent->signal_child_pid = task->pid;
    parent->signal_child_code = event == LINUX_WUNTRACED ? 5 : 6; /* CLD_STOPPED/CONTINUED. */
    parent->signal_child_status = signal;
}

static bool linux_default_ignored(unsigned number)
{
    return number == LINUX_SIGWINCH || number == LINUX_SIGCONT ||
           number == LINUX_SIGCHLD || number == LINUX_SIGURG;
}

static void linux_queue_signal(struct process *process, struct process *recipient, unsigned number)
{
    if (number == LINUX_SIGCONT || (SIGNAL_BIT(number) & STOP_SIGNALS)) {
        uint64_t clear = number == LINUX_SIGCONT ? STOP_SIGNALS : SIGNAL_BIT(LINUX_SIGCONT);
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            struct process *task = &processes[i];
            if (task->pid && linux_process(task) == process)
                task->linux_pending_signals &= ~clear;
        }
    }
    if (process->stop_signal && (number == LINUX_SIGCONT || number == LINUX_SIGKILL)) {
        process->stop_signal = 0;
        if (number == LINUX_SIGCONT)
            linux_report_job_event(process, LINUX_WCONTINUED, number);
    }
    uint64_t action = process->linux_sigactions[number - 1][0];
    if (action == 1 || (!action && linux_default_ignored(number)))
        return;

    uint64_t signal = SIGNAL_BIT(number);
    if (recipient) {
        recipient->linux_pending_signals |= signal;
        return;
    }

    recipient = process;
    if (process->worker_count && (process->leader_exited || (process->linux_signal_mask & signal))) {
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            struct process *worker = &processes[i];
            if (!worker->pid || worker->thread_leader != process)
                continue;
            if (!(worker->linux_signal_mask & signal)) {
                recipient = worker;
                break;
            }
            if (process->leader_exited)
                recipient = worker;
        }
    }
    recipient->linux_pending_signals |= signal;
}

void process_pty_signal(uint64_t terminal, uint64_t group, unsigned number)
{
    if (!group)
        return;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (!p->pid || p->terminal_id != terminal || p->group != group || p->exited || p->thread_leader)
            continue;
        if (p->abi == PROGRAM_LINUX)
            linux_queue_signal(p, NULL, number);
        else if (number == LINUX_SIGINT)
            finish(p, SOLIN_PROCESS_INTERRUPTED);
    }
}

static void process_pty_detach(struct pty *terminal)
{
    uint64_t id = pty_id(terminal);
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i)
        if (processes[i].pid && processes[i].terminal_id == id)
            processes[i].terminal_id = 0;
    pty_detach(terminal);
}

void process_pty_hangup(struct pty *terminal)
{
    uint64_t group = pty_foreground(terminal);
    if (pty_master_open(terminal)) {
        process_pty_signal(pty_id(terminal), group, LINUX_SIGHUP);
        process_pty_signal(pty_id(terminal), group, LINUX_SIGCONT);
    } else {
        struct process *leader = find_process(pty_session(terminal));
        if (leader && !leader->exited) {
            leader->hungup_group = group;
            linux_queue_signal(leader, NULL, LINUX_SIGHUP);
            linux_queue_signal(leader, NULL, LINUX_SIGCONT);
        }
    }
    process_pty_detach(terminal);
}

static void service_console(void)
{
    bool interruptible = foreground_group > 1;
    bool linux_terminal = console_has_termios();
    if (linux_terminal) {
        interruptible = interruptible && console_linux_interrupts();
    } else {
        for (unsigned i = 0; interruptible && i < SOLIN_PROCESS_MAX; ++i) {
            const struct process *p = &processes[i];
            if (p->pid && p->group == foreground_group && !p->exited && p->terminal_raw)
                interruptible = false;
        }
    }
    if (!console_buffer_input(interruptible))
        return;

    if (!linux_terminal)
        console_print("^C\n");
    process_pty_signal(0, foreground_group, LINUX_SIGINT);
}

static void service_pty_hangups(void)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (p->pid && p->terminal_id && !p->thread_leader && !p->exited &&
            !pty_master_open(pty_find(p->terminal_id)))
            finish(p, SOLIN_PROCESS_INTERRUPTED);
    }
}

static long process_kill(uint64_t pid)
{
    struct process *p = find_process(pid);
    if (pid <= 1 || pid == service_manager || !p || p->exited)
        return -1;
    finish(p, SOLIN_PROCESS_INTERRUPTED);
    return 0;
}

enum { PROCESS_WAIT_BLOCKED = -1001 };
enum { SERVICE_TIMEOUT_MS = 10000 };

static struct process *wait_child(const struct process *parent, uint64_t pid, uint64_t group,
                                  bool *has_child)
{
    *has_child = false;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (p->pid && !p->thread_leader && p->parent == parent->pid && (!pid || p->pid == pid) &&
            (!group || p->group == group)) {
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
    struct process *p = wait_child(current, pid, 0, &has_child);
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

bool process_pid_alive(uint64_t pid)
{
    const struct process *p = find_process(pid);
    return p && !p->exited;
}

/* A local TCP port has exactly one listener. A health probe may wait for
   startup, but another service already owning the port is a definitive miss. */
static long service_listener(unsigned long pid, unsigned long port, bool wait)
{
    const struct process *root = find_process(pid);
    if (!pid || !port || port > UINT16_MAX || !root || root->exited || root->service_root != pid)
        return 0;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && !p->exited && fd_listens_on(&p->descriptors, port))
            return p->service_root == pid;
    }
    return wait ? SOLIN_FD_BLOCKED : 0;
}

void service_trial_finished(bool confirmed)
{
    if (current->pid == service_lease_owner)
        service_lease_confirmed = confirmed;
    /* A dropped candidate data tree may have held a working directory of
       another foreground job. Its files remain accessible via open handles. */
    if (!confirmed)
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i)
            if (processes[i].pid && !store_directory(processes[i].cwd))
                processes[i].cwd = ROOT_SLOT;
}

bool service_package_access(const char *restore_name)
{
    if (restore_name)
        return current->pid == service_lease_owner && !strcmp(restore_name, service_lease_name);
    return !service_lease_owner || current->pid == service_lease_owner;
}

bool process_is_service_manager(void)
{
    return current && current->pid && current->pid == service_manager;
}

static struct process *service_next_client(void)
{
    struct process *first = NULL;
    uint64_t now = uptime_millis();
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (p->service_request == SERVICE_REQUEST_QUEUED && p->service_deadline > now &&
            (!first || p->service_deadline < first->service_deadline))
            first = p;
    }
    return first;
}

static long service_call(uintptr_t request, uintptr_t result)
{
    if (current->service_request == SERVICE_REQUEST_REPLIED) {
        current->service_request = SERVICE_REQUEST_NONE;
        return 0;
    }
    if (!service_manager_ready || process_is_service_manager()) {
        current->service_request = SERVICE_REQUEST_NONE;
        return SOLIN_SERVICE_OFFLINE;
    }
    uint64_t now = uptime_millis();
    if (current->service_request == SERVICE_REQUEST_NONE) {
        if (!user_range(request, sizeof(struct solin_service_request), false) ||
            !user_range(result, sizeof(struct solin_service_result), true))
            return SOLIN_FILE_INVALID;
        current->service_deadline = now + SERVICE_TIMEOUT_MS;
        current->service_request = SERVICE_REQUEST_QUEUED;
    } else if (now >= current->service_deadline) {
        current->service_request = SERVICE_REQUEST_NONE;
        return SOLIN_SERVICE_TIMEOUT;
    }
    return PROCESS_WAIT_BLOCKED;
}

static bool service_ready_changed(uint64_t pid)
{
    const struct process *manager = find_process(pid);
    return !manager || manager->exited || !manager->service_daemon ||
           (service_manager == pid && service_manager_ready);
}

static long service_wait_ready(uint64_t pid)
{
    if (current->pid != 1)
        return SOLIN_FILE_INVALID;
    uint64_t now = uptime_millis();
    if (!current->service_deadline)
        current->service_deadline = now + SERVICE_TIMEOUT_MS;
    if (!service_ready_changed(pid) && now < current->service_deadline)
        return PROCESS_WAIT_BLOCKED;
    current->service_deadline = 0;
    if (service_manager_ready && service_manager == pid)
        return 0;
    return service_ready_changed(pid) ? SOLIN_SERVICE_OFFLINE : SOLIN_SERVICE_TIMEOUT;
}

static bool service_event(const struct process *manager, uint64_t deadline, uint64_t owner)
{
    bool has_child;
    return (deadline && uptime_millis() >= deadline) || (owner && !process_pid_alive(owner)) ||
    wait_child(manager, 0, 0, &has_child);
}

static long service_receive(uintptr_t address, uint64_t deadline, uint64_t owner)
{
    if (!user_range(address, sizeof(struct solin_service_request), true))
        return SOLIN_FILE_INVALID;
    if (service_event(current, deadline, owner))
        return 0;
    struct process *client = service_next_client();
    if (!client)
        return PROCESS_WAIT_BLOCKED;
    /* A blocked client cannot change its validated request or release its buffers. */
    memcpy((void *)address, backing_address(client, client->context.x[0]),
           sizeof(struct solin_service_request));
    client->service_request = SERVICE_REQUEST_IN_FLIGHT;
    return client->pid;
}

static long service_reply(uint64_t pid, uintptr_t address)
{
    struct process *client = find_process(pid);
    if (!client || client->service_request != SERVICE_REQUEST_IN_FLIGHT ||
        !user_range(address, sizeof(struct solin_service_result), false))
        return SOLIN_FILE_INVALID;
    const struct solin_service_result *result = (const void *)address;
    if (result->length > sizeof(result->text))
        return SOLIN_FILE_INVALID;
    memcpy(backing_address(client, client->context.x[1]), result, sizeof(*result));
    client->service_request = SERVICE_REQUEST_REPLIED;
    return 0;
}

static long service_control(unsigned long call, uintptr_t a0, uintptr_t a1, uintptr_t a2)
{
    if (call == SOLIN_SERVICE_WAIT_READY)
        return service_wait_ready(a0);
    if (call == SOLIN_SERVICE_REGISTER) {
        if (service_manager || !current->service_daemon || current->parent != 1)
            return SOLIN_FILE_INVALID;
        for (unsigned i = 0; i < SOLIN_SERVICE_MAX; ++i)
            fd_service_log_clear(i);
        /* Reserve the boot processes, the upcoming shell, and one control client.
           The client can use the otherwise free slot while replacing a service. */
        unsigned reserved = 2;
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i)
            if (processes[i].pid)
                ++reserved;
        service_process_limit = reserved < SOLIN_PROCESS_MAX ? SOLIN_PROCESS_MAX - reserved : 0;
        service_manager = current->pid;
        return 0;
    }
    if (!process_is_service_manager())
        return SOLIN_SERVICE_OFFLINE;
    switch (call) {
    case SOLIN_SERVICE_READY:
        service_manager_ready = true;
        return 0;
    case SOLIN_SERVICE_RECEIVE:
        return service_receive(a0, a1, a2);
    case SOLIN_SERVICE_REPLY:
        return service_reply(a0, a1);
    case SOLIN_SERVICE_SET_LEASE:
        if (a0) {
            if (service_lease_owner || !process_pid_alive(a0) ||
                !user_range(a1, sizeof(service_lease_name), false))
                return SOLIN_FILE_BUSY;
            memcpy(service_lease_name, (const void *)a1, sizeof(service_lease_name));
            service_lease_name[sizeof(service_lease_name) - 1] = 0;
        }
        store_freeze_service(NULL);
        service_lease_confirmed = false;
        service_lease_owner = a0;
        return 0;
    case SOLIN_SERVICE_FREEZE_DATA:
        store_freeze_service(a0 && service_lease_owner ? service_lease_name : NULL);
        return 0;
    case SOLIN_SERVICE_LEASE_CONFIRMED:
        return service_lease_confirmed;
    case SOLIN_SERVICE_STOP_TREE:
        if (!a0)
            return SOLIN_FILE_INVALID;
        stop_service_tree(a0);
        return 0;
    case SOLIN_SERVICE_LOG_OPEN:
        return a0 < SOLIN_SERVICE_MAX ? fd_service_log_open(&current->descriptors, a0) :
                                       SOLIN_FILE_INVALID;
    case SOLIN_SERVICE_LOG_READ:
        if (a0 >= SOLIN_SERVICE_MAX || !user_range(a1, SOLIN_SERVICE_LOG_MAX, true))
            return SOLIN_FILE_INVALID;
        return fd_service_log_read(a0, (char *)a1);
    case SOLIN_SERVICE_LOG_CLEAR:
        if (a0 >= SOLIN_SERVICE_MAX)
            return SOLIN_FILE_INVALID;
        fd_service_log_clear(a0);
        return 0;
    case SOLIN_SERVICE_OWNER_ALIVE:
        return process_pid_alive(a0);
    default:
        return SOLIN_FILE_INVALID;
    }
}

static unsigned process_state(const struct process *p)
{
    if (p->exited)
        return SOLIN_PROCESS_EXITED;
    for (unsigned i = 0; i < cpu_count; ++i)
        if (p == cpus[i].task)
            return SOLIN_PROCESS_RUNNING;
    return p->blocked ? SOLIN_PROCESS_WAITING : SOLIN_PROCESS_RUNNABLE;
}

static void process_counts(unsigned *total, unsigned *runnable)
{
    *total = *runnable = 0;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid) {
            ++*total;
            if (!p->exited && !p->blocked)
                ++*runnable;
        }
    }
}

static void update_load_average(void)
{
    uint64_t now = uptime_millis();
    if (now < load_deadline_ms)
        return;
    unsigned total, runnable;
    process_counts(&total, &runnable);
    uint64_t samples = (now - load_deadline_ms) / 5000 + 1;
    load_deadline_ms += samples * 5000;

    /* Fixed-point five-second decay factors for 1, 5 and 15 minutes. */
    static const unsigned decay[] = {1884, 2014, 2037};
    uint64_t active = runnable * PROCFS_LOAD_SCALE;
    while (samples--) {
        bool changed = false;
        for (unsigned i = 0; i < 3; ++i) {
            uint64_t previous = load_average[i];
            uint64_t value = previous * decay[i] + active * (PROCFS_LOAD_SCALE - decay[i]);
            if (previous < active)
                value += PROCFS_LOAD_SCALE - 1;
            load_average[i] = value / PROCFS_LOAD_SCALE;
            changed |= previous != load_average[i];
        }
        if (!changed)
            break;
    }
}

void procfs_system_get(struct procfs_system_info *info)
{
    update_load_average();
    *info = (struct procfs_system_info){
        .elapsed_ticks = uptime_ticks(), .boot_time = boot_time, .last_pid = next_pid - 1,
        .cpu_count = cpu_count,
    };
    uint64_t now = timer_ticks();
    for (unsigned i = 0; i < cpu_count; ++i) {
        const struct cpu_state *cpu = &cpus[i];
        uint64_t accounted = cpu->user_ticks + cpu->idle_ticks;
        uint64_t elapsed = now - cpu->started_at;
        info->cpu[i] = (struct procfs_cpu_info){
            cpu->user_ticks, elapsed > accounted ? elapsed - accounted : 0, cpu->idle_ticks,
        };
    }
    memcpy(info->load, load_average, sizeof(info->load));
    process_counts(&info->processes, &info->runnable);
}

uint64_t procfs_process_pid(unsigned slot)
{
    return slot < SOLIN_PROCESS_MAX && !processes[slot].thread_leader ? processes[slot].pid : 0;
}

static unsigned process_page_count(const struct process *p)
{
    return (p->abi == PROGRAM_LINUX ? linux_window_size(p->memory_base) : BLOCK_SIZE) / SOLIN_PAGE_SIZE;
}

size_t procfs_unused_process_kib(void)
{
    size_t unused = process_backing_bytes() / SOLIN_PAGE_SIZE;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (!p->pid || p->exited || p->thread_leader || p->vfork_parent)
            continue;
        unsigned pages = process_page_count(p);
        for (unsigned j = 0; j < pages; ++j)
            unused -= p->tables->app[j] != 0;
    }
    return unused * (SOLIN_PAGE_SIZE / 1024);
}

bool procfs_process_get(uint64_t pid, struct procfs_process_info *info)
{
    const struct process *p = find_process(pid);
    if (!p || !info)
        return p != NULL;

    static const char states[] = {'R', 'R', 'S', 'Z'};
    const struct process *leader = linux_process((struct process *)p);
    *info = (struct procfs_process_info){
        .parent = p->parent, .group = p->group, .session = p->session,
        .foreground_group = foreground_group,
        .started_ms = p->started_ms, .user_ticks = p->user_ticks,
        .system_ticks = p->system_ticks, .cwd = p->cwd, .executable = p->executable,
        .voluntary_switches = p->voluntary_switches, .involuntary_switches = p->involuntary_switches,
        .uid = {leader->uid.real, leader->uid.effective, leader->uid.saved},
        .gid = {leader->gid.real, leader->gid.effective, leader->gid.saved},
        .state = states[process_state(p)],
    };
    memcpy(info->name, p->name, sizeof(info->name));
    if (p->exited)
        return true;

    if (leader->stop_signal)
        info->state = 'T';
    const struct pty *terminal = pty_find(p->terminal_id);
    if (terminal) {
        info->tty_device = 0x8800 | pty_number(terminal);
        info->foreground_group = pty_foreground(terminal);
    }

    unsigned pages = process_page_count(p);
    for (unsigned i = 0; i < pages; ++i) {
        uint64_t descriptor = p->tables->app[i];
        if (!descriptor)
            continue;
        /* Process pages have private physical backing and are never swapped. */
        ++info->virtual_pages;
        ++info->resident_pages;
        if (!(descriptor & USER_XN))
            ++info->text_pages;
        if (!(descriptor & READ_ONLY))
            ++info->data_pages;
    }
    for (int fd = 0; p->session == 1 && fd < 3; ++fd) {
        struct fd_info descriptor;
        if (fd_get_info(&p->descriptors, fd, &descriptor) == 0 && descriptor.type == FD_TERMINAL)
            info->terminal = true;
    }
    return true;
}

void procfs_process_owner(uint64_t pid, uint32_t *uid, uint32_t *gid)
{
    struct process *process = find_process(pid);
    if (process) {
        const struct process *leader = linux_process(process);
        *uid = leader->uid.effective;
        *gid = leader->gid.effective;
    }
}

bool procfs_process_can_inspect(uint64_t pid)
{
    struct process *target = find_process(pid);
    if (!target || target->exited)
        return false;
    uint32_t uid = process_user_id(true);
    const struct process_ids *ids = &linux_process(target)->uid;
    return !uid || (uid == ids->real && uid == ids->effective && uid == ids->saved);
}

long procfs_process_fd_path(uint64_t pid, unsigned fd, char *buffer, size_t count)
{
    if (!procfs_process_can_inspect(pid))
        return SOLIN_FILE_MISSING;
    struct process *process = find_process(pid);
    const struct fd_table *table = &linux_process(process)->descriptors;
    struct fd_info info;
    if (fd_get_info(table, fd, &info) < 0)
        return SOLIN_FILE_MISSING;
    if (info.type == FD_FILE || info.type == FD_DIRECTORY)
        return count ? procfs_store_path(info.slot, buffer, count) : 0;
    const char *path = NULL;
    struct pty *terminal = procfs_pts_terminal(info.proc_node);
    char slave[] = "/dev/pts/0";
    _Static_assert(PTY_COUNT <= 10, "single-digit slave numbers");
    if (terminal) {
        slave[sizeof(slave) - 2] += pty_number(terminal);
        path = slave;
    } else if (info.proc_node == DEVFS_PTMX) {
        path = "/dev/ptmx";
    } else if (info.proc_node == DEVFS_NULL) {
        path = "/dev/null";
    } else if (info.proc_node == DEVFS_URANDOM) {
        path = "/dev/urandom";
    }
    if (!path)
        return SOLIN_FILE_MISSING;
    size_t size = strlen(path);
    if (size > count)
        size = count;
    if (size)
        memcpy(buffer, path, size);
    return size;
}

size_t procfs_process_cmdline(uint64_t pid, void *buffer, size_t count, uint64_t offset)
{
    const struct process *p = find_process(pid);
    if (!p || p->exited || offset >= p->argv_size)
        return 0;
    if (count > p->argv_size - offset)
        count = p->argv_size - offset;
    size_t copied = 0;
    while (copied < count) {
        uintptr_t address = p->argv_start + offset + copied;
        if ((*page_descriptor(p, address) & (TABLE_OR_PAGE | USER)) != (TABLE_OR_PAGE | USER))
            break;
        size_t bytes = SOLIN_PAGE_SIZE - (address & (SOLIN_PAGE_SIZE - 1ul));
        if (bytes > count - copied)
            bytes = count - copied;
        memcpy((char *)buffer + copied, backing_address(p, address), bytes);
        copied += bytes;
    }
    return copied;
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
        memcpy(info.name, p->name, sizeof(info.name) - 1);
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
    return store_lookup_at(current ? linux_process(current)->cwd : ROOT_SLOT,
                           name, directory_suffix, path);
}

const char *process_follow(const char *name, bool directory_suffix, struct path *path)
{
    return store_follow_at(current ? linux_process(current)->cwd : ROOT_SLOT,
                           name, directory_suffix, path);
}

bool process_uses_directory(unsigned slot)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && !p->thread_leader && !p->exited && p->cwd == slot)
            return true;
    }
    return false;
}

bool process_uses_directory_tree(unsigned slot)
{
    if (slot >= FILE_COUNT)
        return false;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && !p->thread_leader && !p->exited)
            for (unsigned dir = p->cwd; dir < FILE_COUNT; dir = store_parent(dir))
                if (dir == slot)
                    return true;
    }
    return false;
}

bool process_uses_executable(unsigned slot)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && !p->exited && p->executable == slot)
            return true;
    }
    return false;
}

uint64_t process_current_pid(void)
{
    return current ? linux_process(current)->pid : 0;
}

static long process_chdir(uintptr_t address)
{
    struct path path;
    long result = user_path_follow(address, false, &path);
    if (result < 0)
        return result;
    if (path.slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (!store_directory(path.slot))
        return SOLIN_FILE_NOT_DIRECTORY;
    if (store_package_trial_hidden(path.slot))
        return SOLIN_FILE_BUSY;
    current->cwd = path.slot;
    return 0;
}

static long process_getcwd(uintptr_t address, size_t capacity)
{
    return user_directory_path(current->cwd, address, capacity);
}

static uintptr_t load_linux_stack(struct process *process, const struct program *program,
                                  uintptr_t interpreter_base, uintptr_t cursor, unsigned argc,
                                  unsigned envc, const uintptr_t addresses[], uintptr_t execfn,
                                  uintptr_t random)
{
    enum { AUX_NULL = 0, AUX_PHDR = 3, AUX_PHENT = 4, AUX_PHNUM = 5,
           AUX_PAGESZ = 6, AUX_BASE = 7, AUX_FLAGS = 8, AUX_ENTRY = 9,
           AUX_UID = 11, AUX_EUID = 12, AUX_GID = 13, AUX_EGID = 14,
           AUX_HWCAP = 16, AUX_CLKTCK = 17, AUX_SECURE = 23, AUX_RANDOM = 25,
           AUX_HWCAP2 = 26, AUX_EXECFN = 31 };
    /* Report optional vector instructions only when the virtual CPU exposes them. */
    uint64_t isar0, isar1;
    arch_instruction_features(&isar0, &isar1);
    const uintptr_t hwcap = 3ul | (((isar0 >> 44) & 15) ? 1ul << 20 : 0); /* FP, ASIMD, ASIMDDP */
    const uintptr_t hwcap2 = ((isar1 >> 52) & 15) ? 1ul << 13 : 0; /* I8MM */
    const uintptr_t program_headers[] = {AUX_PHDR, program->phdr, AUX_PHENT, sizeof(Elf64_Phdr),
                                         AUX_PHNUM, program->phnum};
    const uintptr_t random_aux[] = {AUX_RANDOM, random};
    const uintptr_t auxv[] = {AUX_PAGESZ, SOLIN_PAGE_SIZE, AUX_BASE, interpreter_base, AUX_FLAGS, 0,
                             AUX_ENTRY, program->entry, AUX_UID, process->uid.real,
                             AUX_EUID, process->uid.effective, AUX_GID, process->gid.real,
                             AUX_EGID, process->gid.effective, AUX_HWCAP, hwcap, AUX_HWCAP2, hwcap2,
                             AUX_CLKTCK, PROCFS_CLOCK_TICKS,
                             AUX_SECURE, process->uid.real != process->uid.effective ||
                                         process->gid.real != process->gid.effective, AUX_EXECFN, execfn,
                             AUX_NULL, 0};
    size_t phdr_bytes = program->phdr ? sizeof(program_headers) : 0;
    size_t random_bytes = random ? sizeof(random_aux) : 0;
    size_t vectors_bytes = (argc + envc + 3) * sizeof(uintptr_t);
    cursor = (cursor - vectors_bytes - phdr_bytes - random_bytes - sizeof(auxv)) & ~15ul;
    uintptr_t *vectors = backing_address(process, cursor);
    vectors[0] = argc;
    memcpy(vectors + 1, addresses, vectors_bytes - sizeof(*vectors));
    if (phdr_bytes)
        memcpy(backing_address(process, cursor + vectors_bytes), program_headers, phdr_bytes);
    uintptr_t aux_start = cursor + vectors_bytes + phdr_bytes;
    if (random_bytes)
        memcpy(backing_address(process, aux_start), random_aux, random_bytes);
    memcpy(backing_address(process, aux_start + random_bytes), auxv, sizeof(auxv));
    return cursor;
}

static bool fits_arguments(unsigned argc, const char *const argv[],
                           unsigned envc, const char *const envp[])
{
    if (argc > EXEC_ARG_MAX || envc > SOLIN_ARG_MAX)
        return false;
    size_t remaining = SOLIN_PAGE_SIZE;
    for (unsigned i = 0; i < argc + envc; ++i) {
        const char *value = i < argc ? argv[i] : envp[i - argc];
        size_t bytes = strlen(value) + 1;
        if (bytes > remaining)
            return false;
        remaining -= bytes;
    }
    return true;
}

static uintptr_t load_stack_string(struct process *process, uintptr_t top, const char *value)
{
    size_t bytes = strlen(value) + 1;
    uintptr_t address = top - bytes;
    memcpy(backing_address(process, address), value, bytes);
    return address;
}

static uintptr_t load_stack_random(struct process *process, uintptr_t top)
{
    enum { AUX_RANDOM_BYTES = 16 };
    uintptr_t start = top - AUX_RANDOM_BYTES;
    uintptr_t address = start;
    while (address < top) {
        long count = rng_read(backing_address(process, address), top - address, false);
        if (count <= 0)
            return 0;
        address += count;
    }
    return start;
}

static void load_arguments(struct process *process, const struct program *program,
                           uintptr_t interpreter_base, uintptr_t cursor,
                           unsigned argc, const char *const argv[],
                           unsigned envc, const char *const envp[], const char *execfn)
{
    uintptr_t addresses[EXEC_ARG_MAX + SOLIN_ARG_MAX + 2] = {0};
    for (unsigned i = envc; i > 0; --i)
        addresses[argc + i] = cursor = load_stack_string(process, cursor, envp[i - 1]);
    uintptr_t argv_end = cursor;
    for (unsigned i = argc; i > 0; --i)
        addresses[i - 1] = cursor = load_stack_string(process, cursor, argv[i - 1]);
    process->argv_start = cursor;
    process->argv_size = argv_end - cursor;
    if (program->abi == PROGRAM_LINUX) {
        uintptr_t filename = load_stack_string(process, cursor, execfn);
        uintptr_t random = load_stack_random(process, filename);
        cursor = load_linux_stack(process, program, interpreter_base, random ? random : filename,
                                  argc, envc, addresses, filename, random);
    } else {
        size_t argv_size = (argc + 1) * sizeof(addresses[0]);
        cursor = (cursor - argv_size) & ~15ul;
        memcpy(backing_address(process, cursor), addresses, argv_size);
        process->context.x[0] = argc;
        process->context.x[1] = cursor;
    }
    process->context.sp = cursor;
}

static void load_segment(struct process *process, const struct program_segment *segment)
{
    if (segment->memory_size) {
        uintptr_t start = program_page_start(segment->address);
        uintptr_t end = program_page_end(segment->address + segment->memory_size);
        map_pages(process, start, end - start, segment->flags & PF_W, segment->flags & PF_X);
        if (segment->file_size) {
            size_t prefix = process->abi == PROGRAM_LINUX ? segment->address - start : 0;
            memcpy(backing_address(process, segment->address - prefix),
                   segment->data - prefix, segment->file_size + prefix);
        }
        if (segment->flags & PF_X)
            arch_clean_code((uintptr_t)backing_address(process, start), end - start);
    }
}

static long stage_executable(unsigned slot, uint8_t *staging, unsigned *size)
{
    if (slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (store_package_trial_blocks_program(slot))
        return SOLIN_FILE_BUSY;
    if (store_directory(slot))
        return SOLIN_FILE_IS_DIRECTORY;
    if (!store_executable(slot))
        return SOLIN_PROCESS_EXEC_DENIED;
    *size = store_file_size(slot);
    if (store_read_file(slot, staging, FILE_MAX) != (int)*size)
        return SOLIN_FILE_IO;
    return 0;
}

static bool script_space(char byte)
{
    return byte == ' ' || byte == '\t';
}

/* The text after the interpreter is one optional argument, including any
   interior spaces. Each script name is passed as requested, for its cwd. */
static long resolve_script(const uint8_t *data, unsigned size, char line[SCRIPT_LINE_MAX + 1],
                           const char *args[EXEC_ARG_MAX], unsigned *argc, const char **name,
                           unsigned *slot)
{
    unsigned end = 2;
    while (end < size && end < SCRIPT_LINE_MAX && data[end] != '\n' && data[end] != 0)
        ++end;
    if (end == SCRIPT_LINE_MAX && end < size)
        return SOLIN_PROCESS_NOT_EXECUTABLE;
    memcpy(line, data, end);
    while (end > 2 && script_space(line[end - 1]))
        --end;
    line[end] = 0;

    char *interpreter = line + 2;
    while (script_space(*interpreter))
        ++interpreter;
    if (!*interpreter)
        return SOLIN_PROCESS_NOT_EXECUTABLE;
    char *option = interpreter;
    while (*option && !script_space(*option))
        ++option;
    if (*option) {
        *option++ = 0;
        while (script_space(*option))
            ++option;
    }
    if (strlen(interpreter) >= SOLIN_PATH_MAX)
        return SOLIN_FILE_NAME_TOO_LONG;

    struct path path;
    if (process_user_id(true)) {
        long result = linux_executable_name(linux_process(current)->cwd, interpreter, &path);
        if (result < 0)
            return result == -LINUX_EACCES ? SOLIN_PROCESS_EXEC_DENIED : SOLIN_FILE_MISSING;
    } else if (process_follow(interpreter, false, &path) || path.slot == NO_SLOT) {
        return SOLIN_FILE_MISSING;
    }
    unsigned prefix = *option ? 3 : 2;
    unsigned tail = *argc ? *argc - 1 : 0;
    if (prefix + tail > EXEC_ARG_MAX)
        return SOLIN_PROCESS_ARGUMENTS;
    for (unsigned i = tail; i > 0; --i)
        args[prefix + i - 1] = args[i];
    args[0] = interpreter;
    args[prefix - 1] = *name;
    if (*option)
        args[1] = option;
    *argc = prefix + tail;
    *name = interpreter;
    *slot = path.slot;
    return 0;
}

static long load_process_image(struct process *process, unsigned slot, unsigned argc,
                               const char *const argv[], unsigned envc, const char *const envp[],
                               bool from_linux_exec, const char *name, bool request_large_pie)
{
    uint8_t *staging = (void *)IMAGE_STAGING_BASE;
    char script_lines[SCRIPT_DEPTH_MAX][SCRIPT_LINE_MAX + 1];
    const char *args[EXEC_ARG_MAX];
    memcpy(args, argv, argc * sizeof(args[0]));
    /* A script passes its executable path in argv after the old image is gone. */
    char execfn[SOLIN_PATH_MAX];
    memcpy(execfn, name, strlen(name) + 1);
    const char *image_name = execfn;
    unsigned size, depth = 0;
    for (;;) {
        long result = stage_executable(slot, staging, &size);
        if (result < 0)
            return !from_linux_exec && !depth && result == SOLIN_PROCESS_EXEC_DENIED ?
                SOLIN_PROCESS_NOT_EXECUTABLE : result;
        if (size < 2 || staging[0] != '#' || staging[1] != '!')
            break;
        if (depth == SCRIPT_DEPTH_MAX)
            return SOLIN_PROCESS_INTERPRETER_LOOP;
        result = resolve_script(staging, size, script_lines[depth++], args, &argc,
                                &image_name, &slot);
        if (result < 0)
            return result;
    }

    bool executable = store_program_size(slot) != 0;
    bool explicit_mode = store_explicit_mode(slot);
    bool reuse_backing = process->pid && !process->vfork_parent;
    uintptr_t backing = reuse_backing ? process->backing : 0;
    bool try_large = LINUX_MAX_WINDOW_SIZE > LINUX_WINDOW_SIZE &&
                     (reuse_backing ? process->backing_size == LINUX_MAX_WINDOW_SIZE : request_large_pie);
    uintptr_t pie_base = try_large ? LINUX_LARGE_PIE_BASE : SOLIN_LINUX_PIE_BASE;
    struct program program;
    if (!solin_program_parse_at(staging, size, pie_base, &program))
        return executable ? SOLIN_FILE_BAD_EXECUTABLE : SOLIN_PROCESS_NOT_EXECUTABLE;
    if (program.abi == PROGRAM_SOLIN && process->uid.effective)
        return SOLIN_PROCESS_EXEC_DENIED;
    if (program.abi == PROGRAM_SOLIN &&
        (depth || (!executable && !explicit_mode) || size > PROGRAM_MAX))
        return SOLIN_PROCESS_NOT_EXECUTABLE;

    if (program.base == LINUX_LARGE_PIE_BASE && !reuse_backing) {
        /* Reserve three ordinary backings for a large PIE while it runs. If
           no contiguous range is free, the normal launcher remains usable. */
        backing = allocate_backing(PROGRAM_LINUX, LINUX_MAX_WINDOW_SIZE);
        if (!backing && !program_parse(staging, size, &program))
            return SOLIN_FILE_BAD_EXECUTABLE;
    }
    size_t window = linux_window_size(program.base);

    if (program.abi == PROGRAM_SOLIN)
        envc = 0;
    const char *default_environment[] = {
        "PATH=/bin:/usr/bin", "TERM=xterm", "HOME=/",
        /* Our X11 display has no RENDER extension. GTK can composite into
           image buffers locally and send the completed pixels to the server. */
        "DISPLAY=127.0.0.1:0", "GDK_RENDERING=image",
    };
    if (!from_linux_exec && (program.interpreter || depth)) {
        envc = sizeof(default_environment) / sizeof(*default_environment);
        struct solin_display_size display;
        if (display_dimensions(&display) < 0)
            envc -= 2;
        else
            default_environment[0] = "PATH=/usr/bin:/bin";
        envp = default_environment;
    }
    if (!fits_arguments(argc, args, envc, envp))
        return SOLIN_PROCESS_ARGUMENTS;

    struct program interpreter = {0};
    uintptr_t mmap_start = program.base + LINUX_MMAP_OFFSET;
    if (program.interpreter) {
        struct path path;
        if (process_user_id(true)) {
            long result = linux_executable_name(ROOT_SLOT, program.interpreter, &path);
            if (result < 0)
                return result == -LINUX_EACCES ? SOLIN_PROCESS_EXEC_DENIED : SOLIN_FILE_MISSING;
        } else if (store_follow_at(ROOT_SLOT, program.interpreter, false, &path) ||
                   path.slot == NO_SLOT) {
            return SOLIN_FILE_MISSING;
        }
        if (store_package_trial_blocks_program(path.slot))
            return SOLIN_FILE_BUSY;
        if (store_directory(path.slot))
            return SOLIN_FILE_BAD_EXECUTABLE;
        unsigned interp_size = store_file_size(path.slot);
        staging += FILE_MAX;
        if (store_read_file(path.slot, staging, FILE_MAX) != (int)interp_size)
            return SOLIN_FILE_IO;
        /* Leave brk room through the next aligned boundary, then load musl
           above the main executable. Small images keep their original layout. */
        uintptr_t interp_base = (program.image_end + BLOCK_SIZE - 1) & ~(BLOCK_SIZE - 1);
        if (!program_parse_interpreter(staging, interp_size, interp_base, &interpreter) ||
            interpreter.image_end > program.base + window - LINUX_STACK_SIZE - SOLIN_PAGE_SIZE)
            return SOLIN_FILE_BAD_EXECUTABLE;
        if (mmap_start < interpreter.image_end)
            mmap_start = interpreter.image_end;
    }

    /* Validation is complete. A vfork child can now leave its parent's pages. */
    if (!backing)
        backing = allocate_backing(program.abi, window);
    if (!backing)
        return SOLIN_PROCESS_FULL;
    release_vfork_memory(process);
    process->backing = backing;
    if (!reuse_backing)
        process->backing_size = backing >= NATIVE_POOL_BASE ? BLOCK_SIZE : window;
    release_arena(process);
    reset_process_tables(process, program.abi, program.base);
    process->context = (struct user_context){
        .pc = interpreter.entry ? interpreter.entry : program.entry,
        .pstate = 0x340,
    };
    for (unsigned i = 0; i < program.segment_count; ++i)
        load_segment(process, &program.segments[i]);
    for (unsigned i = 0; i < interpreter.segment_count; ++i)
        load_segment(process, &interpreter.segments[i]);
    size_t stack_size = program.abi == PROGRAM_LINUX ? LINUX_STACK_SIZE : SOLIN_STACK_SIZE;
    uintptr_t stack_base = program.abi == PROGRAM_LINUX ? program.base + window - stack_size
                                                        : SOLIN_USER_STACK;
    map_pages(process, stack_base, stack_size, true, false);
    if (program.legacy_stack)
        map_pages(process, LEGACY_STACK_BASE, LEGACY_STACK_SIZE, true, false);
    load_arguments(process, &program, interpreter.base, stack_base + stack_size,
                   argc, args, envc, envp, execfn);
    process->executable = slot;
    process->linux_brk_start = program.image_end;
    process->linux_brk = program.image_end;
    process->linux_mmap_start = mmap_start;
    process->linux_mmap_scan = mmap_start;
    process->heap_used = 0;
    process->heap_mapped = 0;
    arch_sync_instructions();
    return 0;
}

static long spawn_program(unsigned slot, unsigned argc, const char *const argv[],
                          const struct solin_spawn_options *options, const char *name)
{
    if (slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (store_package_trial_blocks_program(slot))
        return SOLIN_FILE_BUSY;
    if (store_directory(slot))
        return SOLIN_FILE_IS_DIRECTORY;

    bool supervised = (options->flags & SOLIN_SPAWN_SUPERVISED) ||
                      (current && current->service_root);
    struct process *process = available_process(supervised);
    if (!process)
        return SOLIN_PROCESS_FULL;

    struct process *parent = current ? linux_process(current) : NULL;
    process->uid = parent ? parent->uid : (struct process_ids){0};
    process->gid = parent ? parent->gid : (struct process_ids){0};
    long result = load_process_image(process, slot, argc, argv, 0, NULL, false, name,
                                     options->flags & SOLIN_SPAWN_LARGE_PIE);
    if (result < 0)
        return result;

    if (current) {
        const int stdio[] = {options->input_fd, options->output_fd, options->error_fd};
        if (!fd_inherit(&process->descriptors, &current->descriptors, stdio))
            return SOLIN_PROCESS_DESCRIPTORS;
    } else {
        fd_init_stdio(&process->descriptors, true);
    }

    process->socket_deadline = 0;
    process->service_deadline = 0;
    process->service_request = SERVICE_REQUEST_NONE;
    process->service_daemon = false;
    process->alarm_deadline = process->alarm_interval = 0;
    process->ping = (struct ipv4_ping_state){0};
    process->legacy_written = 0;
    process->thread_leader = NULL;
    process->worker_count = 0;
    process->leader_exited = false;
    process->blocked = false;
    process->exited = false;
    process->termination_signal = 0;
    process->stop_signal = process->wait_event = 0;
    process->linux_execed = false;
    process->linux_signal_mask = process->linux_pending_signals = process->linux_wait_signal = 0;
    process->linux_wait = (struct linux_wait){0};
    memset(process->linux_sigactions, 0, sizeof(process->linux_sigactions));
    process->clear_tid = 0;
    process->in_signal_handler = false;
    process->terminal_raw = false;
    process->terminal_id = current ? current->terminal_id : 0;
    process->pty_deadline = process->hungup_group = 0;
    process->boot_shell = false;
    process->cwd = current ? current->cwd : ROOT_SLOT;
    process->umask = current ? current->umask : 022;
    process->supplementary_groups = current ? current->supplementary_groups :
                                             (struct supplementary_groups){0};
    process->parent = current ? current->pid : 0;
    process->pid = next_pid++;
    process->session = current ? current->session : process->pid;
    process->started_ms = uptime_millis();
    process->user_ticks = process->system_ticks = 0;
    process->voluntary_switches = process->involuntary_switches = 0;
    process->service_root = current ? current->service_root : 0;
    if (options->flags & SOLIN_SPAWN_SUPERVISED)
        process->service_root = process->pid;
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
    long result = user_path_follow(name, false, &path);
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
    if (options.flags & ~(SOLIN_SPAWN_FOREGROUND | SOLIN_SPAWN_SAME_GROUP |
                          SOLIN_SPAWN_SUPERVISED | SOLIN_SPAWN_PTY_SESSION | SOLIN_SPAWN_LARGE_PIE))
        return SOLIN_PROCESS_GROUP;
    struct pty *new_terminal = NULL;
    if (options.flags & SOLIN_SPAWN_PTY_SESSION) {
        if (options.flags != SOLIN_SPAWN_PTY_SESSION || options.group)
            return SOLIN_PROCESS_GROUP;
        new_terminal = fd_pty_end(&current->descriptors, options.input_fd, false);
        if (!pty_master_open(new_terminal) || pty_session(new_terminal))
            return SOLIN_PROCESS_DESCRIPTORS;
    }
    if ((options.flags & SOLIN_SPAWN_SUPERVISED) &&
        (!process_is_service_manager() || options.flags != SOLIN_SPAWN_SUPERVISED || options.group))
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

    result = spawn_program(path.slot, argc, argv, &options, (const char *)name);
    if (result > 0 && new_terminal) {
        struct process *child = find_process(result);
        child->session = child->pid;
        child->terminal_id = pty_id(new_terminal);
        pty_attach(new_terminal, child->session);
    }
    if (result > 0 && current->pid == 1) {
        struct path manager;
        if (!store_lookup("/bin/svcd", false, &manager) && manager.slot == path.slot)
            find_process(result)->service_daemon = true;
    }
    if (result > 0 && (options.flags & SOLIN_SPAWN_FOREGROUND)) {
        select_foreground(options.group ? options.group : (uint64_t)result);
        struct path shell;
        if (current->pid == 1 && !current->terminal_id &&
            !store_lookup("/bin/sh", false, &shell) && shell.slot == path.slot)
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

static long process_pty_read(int fd, uintptr_t address, size_t count, unsigned long wait_ms)
{
    struct fd_table *descriptors = &current->descriptors;
    if (!fd_pty_end(descriptors, fd, true))
        return SOLIN_FD_BAD_FD;
    if (wait_ms > UINT32_MAX || !user_range(address, count, true))
        return SOLIN_FILE_INVALID;
    long result = fd_read(descriptors, fd, (void *)address, count, false);
    if (result == SOLIN_FD_BLOCKED) {
        uint64_t now = uptime_millis();
        if (wait_ms && !current->pty_deadline)
            current->pty_deadline = now + wait_ms;
        if (now < current->pty_deadline)
            return SOLIN_FD_BLOCKED;
        result = SOLIN_FD_WOULD_BLOCK;
    }
    current->pty_deadline = 0;
    return result;
}

static bool native_fd_ready(struct process *p, unsigned reads, unsigned writes)
{
    unsigned requested = reads | writes;
    bool console_input = process_terminal_input(p);
    for (unsigned fd = 0; requested; ++fd, requested >>= 1) {
        if (!(requested & 1u))
            continue;
        unsigned bit = 1u << fd;
        unsigned events = (reads & bit ? LINUX_POLLIN : 0) | (writes & bit ? LINUX_POLLOUT : 0);
        if (fd_linux_poll(&p->descriptors, fd, events, console_input))
            return true;
    }
    return false;
}

static long linux_clone(const struct user_context *frame)
{
    enum {
        CLONE_VM = 0x00000100, CLONE_FS = 0x00000200, CLONE_FILES = 0x00000400,
        CLONE_SIGHAND = 0x00000800, CLONE_VFORK = 0x00004000, CLONE_THREAD = 0x00010000,
        CLONE_SYSVSEM = 0x00040000, CLONE_SETTLS = 0x00080000, CLONE_PARENT_SETTID = 0x00100000,
        CLONE_CHILD_CLEARTID = 0x00200000, CLONE_DETACHED = 0x00400000,
        CLONE_CHILD_SETTID = 0x01000000,
    };
    const uint64_t sharing = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD;
    const uint64_t thread_flags = sharing | CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID |
                                  CLONE_CHILD_CLEARTID | CLONE_DETACHED | CLONE_CHILD_SETTID;
    uint64_t flags = frame->x[0];
    bool thread = (flags & sharing) == sharing && !(flags & ~thread_flags);
    bool vfork = flags == (CLONE_VM | CLONE_VFORK | LINUX_SIGCHLD);
    struct process *leader = linux_process(current);

    /* Support the fully shared pthread form and the existing process-creation forms. */
    if (current->vfork_parent || (vfork && current != leader) ||
        (!thread && !vfork && (flags != LINUX_SIGCHLD || frame->x[1])))
        return -LINUX_EINVAL;
    if (thread) {
        if (!frame->x[1] || frame->x[1] % 16)
            return -LINUX_EINVAL;
        if (!user_range(frame->x[1] - 16, 16, true) ||
            ((flags & CLONE_PARENT_SETTID) && !user_range(frame->x[2], sizeof(uint32_t), true)) ||
            ((flags & CLONE_CHILD_SETTID) && !user_range(frame->x[4], sizeof(uint32_t), true)))
            return -LINUX_EFAULT;
    }

    struct process *child = available_process(leader->service_root != 0);
    if (!child)
        return -LINUX_EAGAIN;
    *child = (struct process){
        .context = *frame,
        .backing = child->backing,
        .tables = child->tables,
        .parent = thread ? leader->parent : leader->pid,
        .group = leader->group,
        .group_owner = leader->group_owner,
        .session = leader->session,
        .terminal_id = leader->terminal_id,
        .service_root = leader->service_root,
        .linux_signal_mask = current->linux_signal_mask,
        .signal_return = current->signal_return,
        .signal_return_mask = current->signal_return_mask,
        .in_signal_handler = current->in_signal_handler,
        .cwd = leader->cwd,
        .umask = leader->umask,
        .uid = leader->uid,
        .gid = leader->gid,
        .executable = leader->executable,
        .terminal_raw = leader->terminal_raw,
        .argv_start = leader->argv_start,
        .argv_size = leader->argv_size,
    };
    child->context.x[0] = 0;
    memcpy(child->name, leader->name, sizeof(child->name));
    if (thread || vfork) {
        child->abi = leader->abi;
        child->tables = leader->tables;
        child->backing = leader->backing;
        child->backing_size = leader->backing_size;
        child->memory_base = leader->memory_base;
        if (frame->x[1])
            child->context.sp = frame->x[1];
    } else {
        child->backing_size = linux_window_size(leader->memory_base);
        child->backing = allocate_backing(leader->abi, child->backing_size);
        if (!child->backing)
            return -LINUX_EAGAIN;
        copy_process_memory(child, leader);
    }

    child->pid = next_pid++;
    child->started_ms = uptime_millis();
    if (thread) {
        uint32_t tid = child->pid;
        child->thread_leader = leader;
        if (flags & CLONE_SETTLS)
            child->context.tpidr = frame->x[3];
        if (flags & CLONE_CHILD_CLEARTID)
            child->clear_tid = frame->x[4];
        if (flags & CLONE_PARENT_SETTID)
            memcpy((void *)frame->x[2], &tid, sizeof(tid));
        if (flags & CLONE_CHILD_SETTID)
            memcpy((void *)frame->x[4], &tid, sizeof(tid));
        ++leader->worker_count;
        return child->pid;
    }

    memcpy(child->linux_sigactions, leader->linux_sigactions, sizeof(child->linux_sigactions));
    child->supplementary_groups = leader->supplementary_groups;
    fd_clone(&child->descriptors, &leader->descriptors);
    if (vfork) {
        child->vfork_parent = current;
        current->vfork_child = child;
        return PROCESS_WAIT_BLOCKED;
    }
    return child->pid;
}

static struct process *linux_wait_child(struct process *parent, int32_t selector,
                                       unsigned options, bool *has_child)
{
    uint64_t pid = selector > 0 ? (uint64_t)selector : 0;
    uint64_t group = selector < -1 ? (uint64_t)-(int64_t)selector : 0;
    if (!selector)
        group = parent->group;
    uint64_t parent_pid = linux_process(parent)->pid;
    *has_child = false;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (!p->pid || p->thread_leader || p->parent != parent_pid ||
            (pid && p->pid != pid) || (group && p->group != group))
            continue;
        *has_child = true;
        if (p->exited || (p->wait_event & options))
            return p;
    }
    return NULL;
}

static long linux_wait4(int32_t selector, uintptr_t status, unsigned int options, uintptr_t rusage)
{
    enum { RUSAGE_WORDS = 18 };
    if (options & ~(unsigned)(LINUX_WNOHANG | LINUX_WUNTRACED | LINUX_WCONTINUED))
        return -LINUX_EINVAL;

    bool has_child;
    struct process *child = linux_wait_child(current, selector, options, &has_child);
    if (!has_child)
        return -LINUX_ECHILD;
    if (!child)
        return options & LINUX_WNOHANG ? 0 : PROCESS_WAIT_BLOCKED;

    /* wait4 consumes an exit before copying its results to user memory. */
    uint64_t pid = child->pid;
    int encoded = child->wait_event == LINUX_WUNTRACED ?
        (int)(child->stop_signal << 8) | 0x7f : 0xffff;
    if (child->exited) {
        encoded = child->termination_signal ? (int)child->termination_signal :
                                              (child->status & 255) << 8;
        child->pid = 0;
    }
    child->wait_event = 0;
    if ((status && !user_range(status, sizeof(int), true)) ||
        (rusage && !user_range(rusage, RUSAGE_WORDS * sizeof(uint64_t), true)))
        return -LINUX_EFAULT;

    if (status)
        memcpy((void *)status, &encoded, sizeof(encoded));
    if (rusage)
        memset((void *)rusage, 0, RUSAGE_WORDS * sizeof(uint64_t));
    return pid;
}

static long linux_exec_error(long result)
{
    switch (result) {
    case SOLIN_FILE_MISSING:
    case SOLIN_FILE_PARENT_MISSING: return -LINUX_ENOENT;
    case SOLIN_FILE_NOT_DIRECTORY: return -LINUX_ENOTDIR;
    case SOLIN_FILE_IS_DIRECTORY:
    case SOLIN_PROCESS_EXEC_DENIED: return -LINUX_EACCES;
    case SOLIN_FILE_NAME_TOO_LONG: return -LINUX_ENAMETOOLONG;
    case SOLIN_FILE_BUSY: return -LINUX_EBUSY;
    case SOLIN_FILE_BAD_EXECUTABLE:
    case SOLIN_PROCESS_NOT_EXECUTABLE: return -LINUX_ENOEXEC;
    case SOLIN_PROCESS_ARGUMENTS: return -LINUX_E2BIG;
    case SOLIN_PROCESS_FULL: return -LINUX_ENOMEM;
    case SOLIN_PROCESS_INTERPRETER_LOOP: return -LINUX_ELOOP;
    case SOLIN_FILE_INVALID: return -LINUX_EFAULT;
    default: return -LINUX_EIO;
    }
}

/* Copy both vectors before exec can discard the current address space. */
static long linux_exec_vector(uintptr_t vector, const char *args[SOLIN_ARG_MAX],
                              char buffer[SOLIN_PAGE_SIZE], size_t *used)
{
    if (!vector)
        return 0;

    for (unsigned i = 0; i <= SOLIN_ARG_MAX; ++i) {
        uintptr_t entry = vector + i * sizeof(uintptr_t);
        uintptr_t source;
        if (!user_range(entry, sizeof(source), false))
            return -LINUX_EFAULT;
        memcpy(&source, (const void *)entry, sizeof(source));
        if (!source)
            return i;
        if (i == SOLIN_ARG_MAX)
            return -LINUX_E2BIG;

        args[i] = buffer + *used;
        char byte;
        do {
            if (*used == SOLIN_PAGE_SIZE)
                return -LINUX_E2BIG;
            if (!user_range(source, 1, false))
                return -LINUX_EFAULT;
            byte = *(const char *)source++;
            buffer[(*used)++] = byte;
        } while (byte);
    }
    return -LINUX_E2BIG;
}

static long linux_execve(struct user_context *frame)
{
    if (current->thread_leader || current->worker_count)
        return -LINUX_EBUSY;
    uintptr_t name = frame->x[0];
    struct path path;
    long result = linux_executable_path(current->cwd, name, &path);
    if (result < 0)
        return result;

    const char *argv[SOLIN_ARG_MAX], *envp[SOLIN_ARG_MAX];
    char arguments[SOLIN_PAGE_SIZE];
    size_t used = 0;
    long argc = linux_exec_vector(frame->x[1], argv, arguments, &used);
    if (argc < 0)
        return argc;
    long envc = linux_exec_vector(frame->x[2], envp, arguments, &used);
    if (envc < 0)
        return envc;

    result = load_process_image(current, path.slot, argc, argv, envc, envp, true, (const char *)name, false);
    if (result < 0)
        return linux_exec_error(result);

    current->uid.saved = current->uid.effective;
    current->gid.saved = current->gid.effective;
    memcpy(current->name, store_files()[path.slot].name, sizeof(current->name));
    current->linux_execed = true;
    fd_close_on_exec(&current->descriptors);
    current->clear_tid = 0;
    current->in_signal_handler = false;
    for (unsigned i = 0; i < sizeof(current->linux_sigactions) / sizeof(*current->linux_sigactions); ++i) {
        bool ignored = current->linux_sigactions[i][0] == 1;
        memset(current->linux_sigactions[i], 0, sizeof(current->linux_sigactions[i]));
        current->linux_sigactions[i][0] = ignored;
    }
    arch_switch_tables(current->tables->root);
    *frame = current->context;
    return frame->x[0]; /* The native entry point receives argc in x0. */
}

enum {
    LINUX_PROT_READ = 1, LINUX_PROT_WRITE = 2, LINUX_PROT_EXEC = 4,
    LINUX_MAP_PRIVATE = 2, LINUX_MAP_FIXED = 0x10, LINUX_MAP_ANONYMOUS = 0x20,
    LINUX_MAP_FIXED_NOREPLACE = 0x100000,
};

static bool linux_protection(unsigned prot)
{
    const unsigned valid = LINUX_PROT_READ | LINUX_PROT_WRITE | LINUX_PROT_EXEC;
    const unsigned write_exec = LINUX_PROT_WRITE | LINUX_PROT_EXEC;
    return !(prot & ~valid) && (prot & write_exec) != write_exec;
}

static bool linux_memory_range(uintptr_t start, size_t bytes, uintptr_t limit)
{
    return start == program_page_start(start) && start >= current->memory_base &&
           start <= limit && bytes <= limit - start;
}

static bool linux_pages_all(uintptr_t start, size_t bytes, bool mapped)
{
    for (size_t offset = 0; offset < bytes; offset += SOLIN_PAGE_SIZE) {
        if ((*page_descriptor(current, start + offset) != 0) != mapped)
            return false;
    }
    return true;
}

static void linux_clear_pages(uintptr_t start, size_t bytes)
{
    memset(page_descriptor(current, start), 0, bytes / SOLIN_PAGE_SIZE * sizeof(uint64_t));
    struct process *owner = linux_memory_process(current);
    if (start < owner->linux_mmap_scan && start + bytes > owner->linux_mmap_start)
        owner->linux_mmap_scan = start < owner->linux_mmap_start ? owner->linux_mmap_start : start;
    arch_invalidate_translations();
}

static void linux_protect_pages(uintptr_t start, size_t bytes, unsigned prot)
{
    protect_pages(current, start, bytes, prot != 0, prot & LINUX_PROT_WRITE, prot & LINUX_PROT_EXEC);
    arch_invalidate_translations();
    if (prot & LINUX_PROT_EXEC) {
        arch_clean_code((uintptr_t)backing_address(current, start), bytes);
        arch_sync_instructions();
    }
}

static uintptr_t linux_available_mapping(uintptr_t hint, size_t bytes, uintptr_t limit)
{
    struct process *owner = linux_memory_process(current);
    hint = program_page_start(hint);
    if (hint >= owner->linux_mmap_start && linux_memory_range(hint, bytes, limit) &&
        linux_pages_all(hint, bytes, false))
        return hint;

    /* Skip a prefix that contains only mapped pages. Unmapping moves the cursor
       back, so unhinted allocations still find the first usable hole. */
    size_t available = 0;
    for (uintptr_t end = owner->linux_mmap_scan; end < limit; end += SOLIN_PAGE_SIZE) {
        if (*page_descriptor(current, end)) {
            if (end == owner->linux_mmap_scan)
                owner->linux_mmap_scan += SOLIN_PAGE_SIZE;
            available = 0;
        } else {
            available += SOLIN_PAGE_SIZE;
            if (available == bytes)
                return end + SOLIN_PAGE_SIZE - bytes;
        }
    }
    return 0;
}

static long linux_mmap(uintptr_t address, size_t length, unsigned prot, unsigned flags,
                       int fd, uint64_t offset)
{
    const unsigned valid_flags = LINUX_MAP_PRIVATE | LINUX_MAP_FIXED |
                                 LINUX_MAP_ANONYMOUS | LINUX_MAP_FIXED_NOREPLACE;
    const unsigned fixed = LINUX_MAP_FIXED | LINUX_MAP_FIXED_NOREPLACE;
    if (!length || !linux_protection(prot) || (flags & ~valid_flags) ||
        !(flags & LINUX_MAP_PRIVATE) || offset != program_page_start(offset))
        return -LINUX_EINVAL;
    size_t window = linux_window_size(current->memory_base);
    if (length > window)
        return -LINUX_ENOMEM;
    size_t bytes = round_pages(length);
    uintptr_t limit = current->memory_base + window - LINUX_STACK_SIZE - SOLIN_PAGE_SIZE;

    if (flags & fixed) {
        if (address != program_page_start(address))
            return -LINUX_EINVAL;
        if (!linux_memory_range(address, bytes, limit))
            return -LINUX_ENOMEM;
        if ((flags & LINUX_MAP_FIXED_NOREPLACE) && !linux_pages_all(address, bytes, false))
            return -LINUX_EEXIST;
    } else {
        address = linux_available_mapping(address, bytes, limit);
        if (!address)
            return -LINUX_ENOMEM;
    }

    void *staging = (void *)IMAGE_STAGING_BASE;
    long file_bytes = 0;
    if (!(flags & LINUX_MAP_ANONYMOUS)) {
        size_t capacity = bytes < FILE_MAX ? bytes : FILE_MAX;
        file_bytes = fd_file_pread(&linux_process(current)->descriptors, fd, staging, capacity, offset);
        if (file_bytes < 0)
            return linux_file_result(file_bytes);
    }

    uint8_t *backing = backing_address(current, address);
    if (file_bytes)
        memcpy(backing, staging, file_bytes);
    if ((size_t)file_bytes < bytes)
        memset(backing + file_bytes, 0, bytes - file_bytes);
    linux_protect_pages(address, bytes, prot);
    struct process *owner = linux_memory_process(current);
    if (address <= owner->linux_mmap_scan && address + bytes > owner->linux_mmap_scan)
        owner->linux_mmap_scan = address + bytes;
    return address;
}

static long linux_mprotect(uintptr_t address, size_t length, unsigned prot)
{
    if (!linux_protection(prot) || address != program_page_start(address))
        return -LINUX_EINVAL;
    size_t window = linux_window_size(current->memory_base);
    uintptr_t limit = current->memory_base + window;
    if (length > window || !linux_memory_range(address, round_pages(length), limit))
        return -LINUX_ENOMEM;
    size_t bytes = round_pages(length);
    if (!linux_pages_all(address, bytes, true))
        return -LINUX_ENOMEM;
    linux_protect_pages(address, bytes, prot);
    return 0;
}

static long linux_munmap(uintptr_t address, size_t length)
{
    size_t window = linux_window_size(current->memory_base);
    uintptr_t limit = current->memory_base + window;
    if (!length || length > window || !linux_memory_range(address, round_pages(length), limit))
        return -LINUX_EINVAL;
    linux_clear_pages(address, round_pages(length));
    return 0;
}

static uintptr_t linux_brk(uintptr_t end)
{
    struct process *owner = linux_memory_process(current);
    const uintptr_t limit = (owner->linux_brk_start + BLOCK_SIZE - 1) & ~(BLOCK_SIZE - 1);
    if (end < owner->linux_brk_start || end > limit)
        return owner->linux_brk;

    uintptr_t old_page_end = program_page_end(owner->linux_brk);
    uintptr_t new_page_end = program_page_end(end);
    if (new_page_end > old_page_end) {
        size_t bytes = new_page_end - old_page_end;
        if (!linux_pages_all(old_page_end, bytes, false))
            return owner->linux_brk;
        map_pages(current, old_page_end, bytes, true, false);
        arch_invalidate_translations();
    } else if (new_page_end < old_page_end) {
        linux_clear_pages(new_page_end, old_page_end - new_page_end);
    }
    owner->linux_brk = end;
    return end;
}

static uint64_t linux_pending(const struct process *p, uint64_t mask)
{
    if (p->in_signal_handler)
        mask |= ~UNBLOCKABLE;
    return p->linux_pending_signals & ~mask;
}

static unsigned linux_first_signal(uint64_t pending)
{
    unsigned number = 1;
    while (!(pending & 1)) {
        ++number;
        pending >>= 1;
    }
    return number;
}

struct linux_signal_frame {
    struct {
        int32_t number, error, code, padding;
        int32_t pid, uid, status;
        unsigned char reserved[100];
    } info;
    struct {
        uint64_t flags, link, stack_pointer;
        int32_t stack_flags, stack_padding;
        uint64_t stack_size, signal_mask;
        unsigned char signal_mask_padding[120];
        struct {
            uint64_t fault_address, x[31], sp, pc, pstate;
            _Alignas(16) union {
                unsigned char reserved[4096];
                struct {
                    uint32_t magic, size, fpsr, fpcr;
                    uint64_t registers[64];
                } simd;
            };
        } context;
    } ucontext;
};
_Static_assert(offsetof(struct linux_signal_frame, ucontext) == 128 &&
               offsetof(struct linux_signal_frame, ucontext.context) == 304 &&
               offsetof(struct linux_signal_frame, ucontext.context.reserved) == 592,
               "ARM64 Linux siginfo and ucontext layout");

static bool linux_signal_arguments(struct user_context *frame, unsigned number)
{
    uintptr_t sp = (frame->sp - sizeof(struct linux_signal_frame)) & ~(uintptr_t)15;
    if (!user_range(sp, sizeof(struct linux_signal_frame), true))
        return false;
    struct linux_signal_frame *signal = (void *)sp;
    memset(signal, 0, sizeof(*signal));
    signal->info.number = number;
    if (number == LINUX_SIGCHLD) {
        signal->info.code = current->signal_child_code;
        signal->info.pid = current->signal_child_pid;
        signal->info.status = current->signal_child_status;
    } else {
        signal->info.code = 128; /* SI_KERNEL for a terminal-generated SIGINT. */
    }
    signal->ucontext.stack_flags = 2; /* SS_DISABLE: no alternate stack is installed. */
    signal->ucontext.signal_mask = current->linux_signal_mask;
    memcpy(signal->ucontext.context.x, frame->x, sizeof(frame->x));
    signal->ucontext.context.sp = frame->sp;
    signal->ucontext.context.pc = frame->pc;
    signal->ucontext.context.pstate = frame->pstate;
    signal->ucontext.context.simd.magic = 0x46508001;
    signal->ucontext.context.simd.size = sizeof(signal->ucontext.context.simd);
    signal->ucontext.context.simd.fpcr = frame->fpcr;
    signal->ucontext.context.simd.fpsr = frame->fpsr;
    memcpy(signal->ucontext.context.simd.registers, frame->simd, sizeof(frame->simd));
    frame->sp = sp;
    frame->x[1] = (uintptr_t)&signal->info;
    frame->x[2] = (uintptr_t)&signal->ucontext;
    return true;
}

/* Musl uses a SA_RESTORER trampoline to return through rt_sigreturn. */
static bool deliver_linux_signal(struct user_context *frame)
{
    uint64_t pending = current->linux_wait_signal;
    uint64_t mask = pending ? current->linux_wait.signal_mask : current->linux_signal_mask;
    current->linux_wait_signal = 0;
    if (!pending)
        pending = linux_pending(current, current->linux_signal_mask);
    if (!pending)
        return true;

    unsigned number = linux_first_signal(pending);
    uint64_t bit = SIGNAL_BIT(number);
    current->linux_pending_signals &= ~bit;
    struct process *leader = linux_process(current);
    const uint64_t *action = leader->linux_sigactions[number - 1];
    if (!action[0] && (bit & STOP_SIGNALS)) {
        leader->stop_signal = number;
        linux_report_job_event(leader, LINUX_WUNTRACED, number);
        current->context = *frame;
        return false;
    }
    if (!action[0] && !linux_default_ignored(number)) {
        current->termination_signal = number;
        finish(current, SOLIN_PROCESS_INTERRUPTED);
        return false;
    }
    if (action[0] <= 1)
        return true;
    current->signal_return = *frame;
    current->signal_return_mask = current->linux_signal_mask;
    if ((action[1] & LINUX_SA_SIGINFO) && !linux_signal_arguments(frame, number)) {
        current->termination_signal = 11; /* SIGSEGV */
        finish(current, SOLIN_PROCESS_INTERRUPTED);
        return false;
    }
    current->in_signal_handler = true;
    current->linux_signal_mask = (mask & ~UNBLOCKABLE) | action[3] | bit;
    frame->pc = action[0];
    frame->x[0] = number;
    frame->x[30] = action[2];
    return true;
}

static long linux_sigaction(uint64_t number, uintptr_t set, uintptr_t old, size_t size)
{
    uint64_t replacement[4];
    if (!number || number > 64 || size != 8 || (set && (number == 9 || number == 19)))
        return -LINUX_EINVAL;
    if ((set && !user_range(set, sizeof(replacement), false)) ||
        (old && !user_range(old, sizeof(replacement), true)))
        return -LINUX_EFAULT;
    if (set) {
        memcpy(replacement, (void *)set, sizeof(replacement));
        const uint64_t supported = LINUX_SA_NOCLDSTOP | LINUX_SA_SIGINFO |
                                   LINUX_SA_RESTORER | LINUX_SA_RESTART;
        if (replacement[0] > 1 && (!(replacement[1] & LINUX_SA_RESTORER) ||
            (replacement[1] & ~supported) || !replacement[2]))
            return -LINUX_EINVAL;
        replacement[3] &= ~UNBLOCKABLE;
    }
    uint64_t *action = linux_process(current)->linux_sigactions[number - 1];
    if (old)
        memcpy((void *)old, action, sizeof(replacement));
    if (set) {
        memcpy(action, replacement, sizeof(replacement));
        if (action[0] == 1 || (action[0] == 0 && linux_default_ignored(number)))
            current->linux_pending_signals &= ~SIGNAL_BIT(number);
    }
    return 0;
}

static long linux_sigmask(unsigned how, uintptr_t set, uintptr_t old, size_t size)
{
    if (size != 8 || (set && how > 2))
        return -LINUX_EINVAL;
    if ((set && !user_range(set, 8, false)) || (old && !user_range(old, 8, true)))
        return -LINUX_EFAULT;
    uint64_t mask = 0;
    if (set)
        memcpy(&mask, (void *)set, 8);
    if (old)
        memcpy((void *)old, &current->linux_signal_mask, 8);
    if (set) {
        mask &= ~UNBLOCKABLE;
        if (how == 0)
            current->linux_signal_mask |= mask;
        else if (how == 1)
            current->linux_signal_mask &= ~mask;
        else
            current->linux_signal_mask = mask;
    }
    return 0;
}

static long linux_tty_job_check(const struct pty *terminal, unsigned signal)
{
    struct process *leader = linux_process(current);
    if (!pty_is_linux(terminal) || leader->terminal_id != pty_id(terminal) ||
        leader->group == pty_foreground(terminal))
        return 0;

    uint64_t action = leader->linux_sigactions[signal - 1][0];
    if (action == 1 || (current->linux_signal_mask & SIGNAL_BIT(signal)))
        return signal == LINUX_SIGTTIN ? -LINUX_EIO : 0;

    /* A group with a parent in another group of this session can be resumed. */
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *member = &processes[i];
        if (!member->pid || member->thread_leader || member->exited || member->group != leader->group)
            continue;
        const struct process *parent = find_process(member->parent);
        if (parent && !parent->exited && parent->session == leader->session &&
            parent->group != leader->group) {
            process_pty_signal(leader->terminal_id, leader->group, signal);
            return action ? -LINUX_EINTR : SOLIN_FD_BLOCKED;
        }
    }
    return -LINUX_EIO;
}

static long linux_terminal_ioctl(int fd, unsigned command, uintptr_t address)
{
    enum {
        TCGETS = 0x5401, TCSETS = 0x5402, TCSETSW = 0x5403, TCSETSF = 0x5404,
        TCFLSH = 0x540b, TIOCSCTTY = 0x540e, TIOCGPGRP = 0x540f, TIOCSPGRP = 0x5410,
        TIOCGWINSZ = 0x5413, TIOCSWINSZ = 0x5414, FIONREAD = 0x541b, FIONBIO = 0x5421,
        TIOCNOTTY = 0x5422, TIOCGSID = 0x5429, TIOCGPTN = 0x80045430,
        TIOCSPTLCK = 0x40045431, TIOCGPTLCK = 0x80045439,
    };
    struct process *leader = linux_process(current);
    struct fd_table *descriptors = &leader->descriptors;
    struct fd_info info;
    if (fd_get_info(descriptors, fd, &info) < 0)
        return -LINUX_EBADF;
    if (command == FIONBIO) {
        int enabled;
        if (!user_range(address, sizeof(enabled), false))
            return -LINUX_EFAULT;
        memcpy(&enabled, (const void *)address, sizeof(enabled));
        unsigned flags = fd_get_flags(descriptors, fd);
        fd_set_flags(descriptors, fd,
                     enabled ? flags | FD_NONBLOCK : flags & ~FD_NONBLOCK);
        return 0;
    }
    if (info.type != FD_TERMINAL)
        return -LINUX_ENOTTY;
    struct pty *terminal = fd_pty_end(descriptors, fd, true);
    bool master = terminal != NULL;
    if (!master)
        terminal = fd_pty_end(descriptors, fd, false);
    bool unix98 = pty_is_linux(terminal);
    bool foreground = terminal ? master || unix98 || (current->terminal_id == pty_id(terminal) &&
                                                       process_terminal_input(current)) :
                                 process_terminal_foreground();
    if (unix98 && !master &&
        (command == TCSETS || command == TCSETSW || command == TCSETSF ||
         command == TCFLSH || command == TIOCSPGRP || command == TIOCSWINSZ)) {
        long result = linux_tty_job_check(terminal, LINUX_SIGTTOU);
        if (result)
            return result;
    }

    struct linux_termios mode;
    switch (command) {
    case TIOCGPTN:
    case TIOCGPTLCK:
    case FIONREAD: {
        if (command == FIONREAD ? !terminal : !master || !unix98)
            return -LINUX_ENOTTY;
        if (!user_range(address, sizeof(int32_t), true))
            return -LINUX_EFAULT;
        int32_t value = command == TIOCGPTN ? pty_number(terminal) :
                        command == TIOCGPTLCK ? pty_locked(terminal) :
                        pty_input_available(terminal, master);
        memcpy((void *)address, &value, sizeof(value));
        return 0;
    }
    case TIOCSPTLCK: {
        if (!master || !unix98)
            return -LINUX_ENOTTY;
        if (!user_range(address, sizeof(int32_t), false))
            return -LINUX_EFAULT;
        int32_t locked;
        memcpy(&locked, (const void *)address, sizeof(locked));
        pty_set_locked(terminal, locked != 0);
        return 0;
    }
    case TIOCSCTTY:
        if (!unix98 || master)
            return -LINUX_ENOTTY;
        if (!pty_master_open(terminal))
            return -LINUX_EIO;
        if (leader->session != leader->pid)
            return -LINUX_EPERM;
        if (linux_controlling_pty() == terminal)
            return 0;
        if (leader->terminal_id)
            return -LINUX_EPERM;
        if (pty_session(terminal)) {
            if (address != 1 || leader->uid.effective)
                return -LINUX_EPERM;
            process_pty_detach(terminal);
        }
        linux_acquire_pty(terminal);
        return 0;
    case TIOCNOTTY:
        if (!unix98 || master || linux_controlling_pty() != terminal)
            return -LINUX_ENOTTY;
        if (leader->session == leader->pid) {
            process_pty_hangup(terminal);
        } else {
            for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
                struct process *task = &processes[i];
                if (task->pid && linux_process(task) == leader)
                    task->terminal_id = 0;
            }
        }
        return 0;
    case TCGETS:
        if (!user_range(address, sizeof(mode), true))
            return -LINUX_EFAULT;
        mode = terminal ? pty_get_termios(terminal) : console_get_termios();
        memcpy((void *)address, &mode, sizeof(mode));
        return 0;
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
        if (!user_range(address, sizeof(mode), false))
            return -LINUX_EFAULT;
        if (!foreground)
            return -LINUX_EIO;
        memcpy(&mode, (const void *)address, sizeof(mode));
        if (terminal) {
            if (command != TCSETS && pty_output_pending(terminal))
                return SOLIN_FD_BLOCKED;
            if (command == TCSETSF)
                pty_flush(terminal, true, false);
            pty_set_termios(terminal, &mode);
        } else {
            if (command == TCSETSF)
                console_flush_input();
            console_set_termios(&mode);
        }
        return 0;
    case TCFLSH:
        if (address > 2)
            return -LINUX_EINVAL;
        if (!foreground)
            return -LINUX_EIO;
        if (terminal)
            pty_flush(terminal, address != 1, address != 0);
        else if (address != 1)
            console_flush_input();
        return 0;
    case TIOCGWINSZ: {
        uint16_t winsize[4] = {24, 80, 0, 0};
        if (!user_range(address, sizeof(winsize), true))
            return -LINUX_EFAULT;
        if (terminal)
            pty_get_size(terminal, winsize);
        memcpy((void *)address, winsize, sizeof(winsize));
        return 0;
    }
    case TIOCSWINSZ: {
        uint16_t winsize[4];
        if (!terminal)
            return -LINUX_ENOTTY;
        if (!user_range(address, sizeof(winsize), false))
            return -LINUX_EFAULT;
        memcpy(winsize, (const void *)address, sizeof(winsize));
        pty_set_size(terminal, winsize);
        return 0;
    }
    case TIOCGSID:
    case TIOCGPGRP: {
        if (!terminal || (!master && current->terminal_id != pty_id(terminal)))
            return -LINUX_ENOTTY;
        if (command == TIOCGSID && unix98 && !pty_session(terminal))
            return -LINUX_ENOTTY;
        if (!user_range(address, sizeof(int32_t), true))
            return -LINUX_EFAULT;
        int32_t value = command == TIOCGSID ? pty_session(terminal) : pty_foreground(terminal);
        memcpy((void *)address, &value, sizeof(value));
        return 0;
    }
    case TIOCSPGRP: {
        if (!terminal || current->terminal_id != pty_id(terminal))
            return -LINUX_ENOTTY;
        int32_t group;
        if (!user_range(address, sizeof(group), false))
            return -LINUX_EFAULT;
        memcpy(&group, (const void *)address, sizeof(group));
        if (group <= 0)
            return -LINUX_EINVAL;
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            const struct process *p = &processes[i];
            if (p->pid && !p->exited && !p->thread_leader && p->group == (uint64_t)group &&
                p->session == current->session) {
                pty_set_foreground(terminal, group, (uint64_t)group == current->group ?
                                                     current->group_owner : current->pid);
                return 0;
            }
        }
        return -LINUX_EPERM;
    }
    default:
        return -LINUX_ENOTTY;
    }
}

struct linux_timespec { int64_t seconds, nanoseconds; };

static long linux_wait_deadline(uintptr_t timeout, uint64_t *deadline)
{
    struct linux_timespec time;
    if (!user_range(timeout, sizeof(time), false))
        return -LINUX_EFAULT;
    memcpy(&time, (const void *)timeout, sizeof(time));
    if (time.seconds < 0 || time.nanoseconds < 0 || time.nanoseconds >= 1000000000)
        return -LINUX_EINVAL;

    uint64_t now = timer_ticks(), frequency = timer_frequency();
    uint64_t nanos = ((uint64_t)time.nanoseconds * frequency + 999999999) / 1000000000;
    *deadline = (uint64_t)time.seconds <= (UINT64_MAX - now - nanos) / frequency ?
                now + time.seconds * frequency + nanos : UINT64_MAX;
    return 0;
}

static long linux_futex_deadline(uintptr_t timeout, bool absolute, bool realtime, uint64_t *deadline)
{
    if (!absolute)
        return linux_wait_deadline(timeout, deadline);
    struct linux_timespec ts;
    if (!user_range(timeout, sizeof(ts), false))
        return -LINUX_EFAULT;
    memcpy(&ts, (const void *)timeout, sizeof(ts));
    if (ts.seconds < 0 || ts.nanoseconds < 0 || ts.nanoseconds >= 1000000000)
        return -LINUX_EINVAL;
    uint64_t origin = 0;
    if (realtime) {
        ts.seconds -= wall_seconds();
        if (ts.seconds < 0)
            return -LINUX_ETIMEDOUT;
        origin = timer_ticks();
    }
    uint64_t hz = timer_frequency();
    uint64_t fraction = ((uint64_t)ts.nanoseconds * hz + 999999999) / 1000000000;
    *deadline = (uint64_t)ts.seconds > (UINT64_MAX - origin - fraction) / hz ? UINT64_MAX :
                origin + (uint64_t)ts.seconds * hz + fraction;
    return *deadline <= timer_ticks() ? -LINUX_ETIMEDOUT : 0;
}

static long linux_futex(const uint64_t a[6])
{
    enum { WAIT = 0, WAKE = 1, REQUEUE = 3, WAIT_BITSET = 9, WAKE_BITSET = 10,
           PRIVATE = 128, CLOCK_REALTIME = 256 };
    unsigned op = (unsigned)a[1] & ~(PRIVATE | CLOCK_REALTIME);
    if ((op != WAIT && op != WAKE && op != REQUEUE && op != WAIT_BITSET && op != WAKE_BITSET) ||
        ((a[1] & CLOCK_REALTIME) && op != WAIT_BITSET))
        return -LINUX_ENOSYS;
    uint32_t mask = op == WAIT_BITSET || op == WAKE_BITSET ? (uint32_t)a[5] : UINT32_MAX;
    struct linux_wait *wait = &current->linux_wait;
    if (!wait->active) {
        if ((a[0] & 3) || !mask)
            return -LINUX_EINVAL;
        if (!user_range(a[0], sizeof(uint32_t), false))
            return -LINUX_EFAULT;
        if (op == WAKE || op == WAKE_BITSET)
            return linux_futex_notify(current, a[0], (uint32_t)a[2], mask, 0);
        if (op == REQUEUE)
            return linux_futex_requeue(a[0], (uint32_t)a[2], (uint32_t)a[3], a[4]);
        uint32_t value;
        memcpy(&value, (const void *)a[0], sizeof(value));
        if (value != (uint32_t)a[2])
            return -LINUX_EAGAIN;
        uint64_t deadline = 0;
        if (a[3]) {
            long result = linux_futex_deadline(a[3], op == WAIT_BITSET,
                                               (a[1] & CLOCK_REALTIME) != 0, &deadline);
            if (result < 0)
                return result;
        }
        wait->futex_address = a[0];
        wait->futex_mask = mask;
        wait->futex_woken = false;
        wait->signal_mask = current->linux_signal_mask;
        wait->deadline = deadline;
        wait->active = true;
    }
    long result = 0;
    if (!wait->futex_woken) {
        uint64_t pending = linux_pending(current, wait->signal_mask);
        if (pending) {
            current->linux_wait_signal = pending;
            result = -LINUX_EINTR;
        } else if (wait->deadline && timer_ticks() >= wait->deadline) {
            result = -LINUX_ETIMEDOUT;
        } else {
            return SOLIN_FD_BLOCKED;
        }
    }
    wait->active = false;
    return result;
}

static bool linux_wait_remaining(uintptr_t result, uint64_t deadline, uint64_t now)
{
    if (!result)
        return true;
    if (!user_range(result, sizeof(struct linux_timespec), true))
        return false;
    uint64_t ticks = deadline > now ? deadline - now : 0;
    uint64_t frequency = timer_frequency();
    const struct linux_timespec remaining = {
        ticks / frequency,
        (ticks % frequency) * 1000000000 / frequency,
    };
    memcpy((void *)result, &remaining, sizeof(remaining));
    return true;
}

static bool linux_wait_expired(const struct process *p)
{
    return p->linux_wait.deadline && timer_ticks() >= p->linux_wait.deadline;
}

static unsigned linux_poll_events(struct process *p, size_t count)
{
    bool console_input = process_terminal_input(p);
    struct fd_table *descriptors = &linux_process(p)->descriptors;
    struct linux_pollfd *entries = p->linux_wait.fds;
    unsigned ready = 0;
    for (size_t i = 0; i < count; ++i) {
        entries[i].revents = fd_linux_poll(descriptors, entries[i].fd, entries[i].events,
                                          console_input);
        ready += entries[i].revents != 0;
    }
    return ready;
}

static unsigned linux_select_events(struct process *p, uint64_t ready_sets[3])
{
    static const unsigned interest[] = {LINUX_POLLIN, LINUX_POLLOUT, LINUX_POLLPRI};
    static const unsigned report[] = {
        LINUX_POLLIN | LINUX_POLLHUP | LINUX_POLLERR,
        LINUX_POLLOUT | LINUX_POLLERR,
        LINUX_POLLPRI,
    };
    struct fd_table *descriptors = &linux_process(p)->descriptors;
    unsigned ready = 0;
    for (unsigned fd = 0; fd < SOLIN_FD_MAX; ++fd) {
        uint64_t bit = 1ul << fd;
        unsigned events = 0;
        for (unsigned i = 0; i < 3; ++i) {
            if (p->linux_wait.select_sets[i] & bit)
                events |= interest[i];
        }
        if (!events)
            continue;
        unsigned available = fd_linux_poll(descriptors, fd, events, process_terminal_input(p));
        for (unsigned i = 0; i < 3; ++i) {
            if (!(events & interest[i]) || !(available & report[i]))
                continue;
            if (ready_sets)
                ready_sets[i] |= bit;
            ++ready;
        }
    }
    return ready;
}

static long linux_pselect(const uint64_t args[6])
{
    /* AArch64 bitsets are rounded to machine words. Our table fits in one. */
    _Static_assert(SOLIN_FD_MAX < 64, "select descriptor bitset");
    int32_t count = args[0];
    uintptr_t timeout = args[4], sigarg = args[5];
    struct linux_wait *wait = &current->linux_wait;
    if (!wait->active) {
        if (count < 0)
            return -LINUX_EINVAL;
        if (timeout && !user_range(timeout, sizeof(struct linux_timespec), true))
            return -LINUX_EFAULT;
        wait->deadline = 0;
        if (timeout) {
            long result = linux_wait_deadline(timeout, &wait->deadline);
            if (result < 0)
                return result;
        }
        wait->signal_mask = current->linux_signal_mask;
        if (sigarg) {
            struct { uintptr_t address; size_t length; } signal_set;
            if (!user_range(sigarg, sizeof(signal_set), false))
                return -LINUX_EFAULT;
            memcpy(&signal_set, (const void *)sigarg, sizeof(signal_set));
            if (signal_set.address) {
                if (signal_set.length != sizeof(wait->signal_mask))
                    return -LINUX_EINVAL;
                if (!user_range(signal_set.address, sizeof(wait->signal_mask), false))
                    return -LINUX_EFAULT;
                memcpy(&wait->signal_mask, (const void *)signal_set.address, sizeof(wait->signal_mask));
                wait->signal_mask &= ~UNBLOCKABLE;
            }
        }
        uint64_t requested = 0;
        uint64_t mask = count >= 64 ? UINT64_MAX : (1ul << count) - 1;
        for (unsigned i = 0; i < 3; ++i) {
            wait->select_sets[i] = 0;
            if (count && args[i + 1]) {
                if (!user_range(args[i + 1], sizeof(uint64_t), true))
                    return -LINUX_EFAULT;
                memcpy(&wait->select_sets[i], (const void *)args[i + 1], sizeof(uint64_t));
                wait->select_sets[i] &= mask;
                requested |= wait->select_sets[i];
            }
        }
        if (requested >> SOLIN_FD_MAX)
            return -LINUX_EBADF;
        for (unsigned fd = 0; fd < SOLIN_FD_MAX; ++fd) {
            if ((requested & (1ul << fd)) &&
                fd_get_flags(&linux_process(current)->descriptors, fd) < 0)
                return -LINUX_EBADF;
        }
        wait->active = true;
    }

    uint64_t ready_sets[3] = {0};
    unsigned ready = linux_select_events(current, ready_sets);
    uint64_t now = timer_ticks();
    uint64_t pending = 0;
    if (!ready && !(wait->deadline && now >= wait->deadline)) {
        pending = linux_pending(current, wait->signal_mask);
        if (!pending)
            return SOLIN_FD_BLOCKED;
    }
    /* A sibling can change these mappings while this thread is blocked. */
    wait->active = false;
    if (!pending) {
        for (unsigned i = 0; i < 3; ++i) {
            if (count && args[i + 1]) {
                if (!user_range(args[i + 1], sizeof(uint64_t), true))
                    return -LINUX_EFAULT;
                memcpy((void *)args[i + 1], &ready_sets[i], sizeof(uint64_t));
            }
        }
    }
    if (!linux_wait_remaining(timeout, wait->deadline, now))
        return -LINUX_EFAULT;
    current->linux_wait_signal = pending;
    return pending ? -LINUX_EINTR : (long)ready;
}

static long linux_ppoll(const uint64_t args[6])
{
    uintptr_t entries = args[0], timeout = args[2], signal_mask = args[3];
    size_t count = args[1];
    struct linux_wait *wait = &current->linux_wait;
    if (!wait->active) {
        if (count > SOLIN_FD_MAX || (signal_mask && args[4] != sizeof(uint64_t)))
            return -LINUX_EINVAL;
        if ((count && !user_range(entries, count * sizeof(*wait->fds), true)) ||
            (timeout && !user_range(timeout, sizeof(struct linux_timespec), true)) ||
            (signal_mask && !user_range(signal_mask, sizeof(uint64_t), false)))
            return -LINUX_EFAULT;
        wait->deadline = 0;
        if (timeout) {
            long result = linux_wait_deadline(timeout, &wait->deadline);
            if (result < 0)
                return result;
        }
        wait->signal_mask = current->linux_signal_mask;
        if (signal_mask)
            memcpy(&wait->signal_mask, (const void *)signal_mask, sizeof(wait->signal_mask));
        if (count)
            memcpy(wait->fds, (const void *)entries, count * sizeof(*wait->fds));
        wait->active = true;
    }

    unsigned ready = linux_poll_events(current, count);
    uint64_t now = timer_ticks();
    uint64_t pending = 0;
    if (!ready && !(wait->deadline && now >= wait->deadline)) {
        pending = linux_pending(current, wait->signal_mask);
        if (!pending)
            return SOLIN_FD_BLOCKED;
    }
    wait->active = false;
    if (count) {
        if (!user_range(entries, count * sizeof(*wait->fds), true))
            return -LINUX_EFAULT;
        memcpy((void *)entries, wait->fds, count * sizeof(*wait->fds));
    }
    if (!linux_wait_remaining(timeout, wait->deadline, now))
        return -LINUX_EFAULT;
    current->linux_wait_signal = pending;
    return pending ? -LINUX_EINTR : (long)ready;
}

static long linux_epoll_pwait(const uint64_t args[6])
{
    int32_t timeout = args[3];
    uintptr_t signal_mask = args[4];
    struct linux_wait *wait = &current->linux_wait;
    if (!wait->active) {
        wait->signal_mask = current->linux_signal_mask;
        if (signal_mask) {
            if (args[5] != sizeof(wait->signal_mask))
                return -LINUX_EINVAL;
            if (!user_range(signal_mask, sizeof(wait->signal_mask), false))
                return -LINUX_EFAULT;
            memcpy(&wait->signal_mask, (const void *)signal_mask, sizeof(wait->signal_mask));
            wait->signal_mask &= ~UNBLOCKABLE;
        }
        wait->deadline = 0;
        if (timeout > 0) {
            uint64_t frequency = timer_frequency();
            wait->deadline = timer_ticks() + ((uint64_t)timeout * frequency + 999) / 1000;
        }
        wait->active = true;
    }

    long ready = fd_linux_epoll_collect(&linux_process(current)->descriptors,
                                        args[0], args[1], args[2]);
    uint64_t pending = 0;
    if (!ready && timeout != 0 && !linux_wait_expired(current)) {
        pending = linux_pending(current, wait->signal_mask);
        if (!pending)
            return SOLIN_FD_BLOCKED;
    }
    wait->active = false;
    current->linux_wait_signal = pending;
    return pending ? -LINUX_EINTR : ready;
}

static long linux_nanosleep(uintptr_t duration, uintptr_t remaining)
{
    struct linux_wait *wait = &current->linux_wait;
    if (!wait->active) {
        long result = linux_wait_deadline(duration, &wait->deadline);
        if (result < 0)
            return result;
        if (remaining && !user_range(remaining, sizeof(struct linux_timespec), true))
            return -LINUX_EFAULT;
        wait->signal_mask = current->linux_signal_mask;
        wait->active = true;
    }
    uint64_t now = timer_ticks();
    if (now >= wait->deadline) {
        wait->active = false;
        return 0;
    }
    if (!linux_pending(current, wait->signal_mask))
        return SOLIN_FD_BLOCKED;

    wait->active = false;
    if (!linux_wait_remaining(remaining, wait->deadline, now))
        return -LINUX_EFAULT;
    return -LINUX_EINTR;
}

static long linux_getrandom(uintptr_t buffer, size_t count, unsigned flags)
{
    enum { NONBLOCK = 1, RANDOM = 2, INSECURE = 4 };
    if ((flags & ~(NONBLOCK | RANDOM | INSECURE)) ||
        (flags & (RANDOM | INSECURE)) == (RANDOM | INSECURE))
        return -LINUX_EINVAL;
    if (count > RNG_READ_MAX)
        count = RNG_READ_MAX;
    if (count && !user_range(buffer, count, true))
        return -LINUX_EFAULT;
    size_t transferred = 0;
    while (transferred < count) {
        long result = rng_read((void *)(buffer + transferred), count - transferred, flags & NONBLOCK);
        if (result <= 0) {
            if (transferred)
                return transferred;
            return result == SOLIN_NET_AGAIN ? -LINUX_EAGAIN : -LINUX_EIO;
        }
        transferred += result;
    }
    return transferred;
}

/* AArch64 Linux uses six fixed-width utsname fields and 64-bit resource limits. */
static long linux_uname(uintptr_t out)
{
    static const char identity[6][65] = {
        "Linux", "solin", "0.17.0-solin", "Solin Linux ABI", "aarch64", "(none)"
    };
    if (!user_range(out, sizeof(identity), true))
        return -LINUX_EFAULT;
    memcpy((void *)out, identity, sizeof(identity));
    return 0;
}

static long linux_prlimit(int pid, unsigned resource, uintptr_t replacement, uintptr_t out)
{
    enum { RLIMIT_FSIZE = 1, RLIMIT_STACK = 3, RLIMIT_CORE = 4,
           RLIMIT_NOFILE = 7, RLIMIT_AS = 9 };
    const struct process *target = pid > 0 ? find_process(pid) : current;
    if (pid < 0 || !target)
        return -LINUX_ESRCH;
    uint64_t limit;
    switch (resource) {
    case RLIMIT_FSIZE: limit = FILE_MAX; break;
    case RLIMIT_STACK: limit = LINUX_STACK_SIZE; break;
    case RLIMIT_CORE: limit = 0; break;
    case RLIMIT_NOFILE: limit = SOLIN_FD_MAX; break;
    case RLIMIT_AS: limit = linux_window_size(target->memory_base); break;
    default: return -LINUX_EINVAL;
    }
    const uint64_t limits[2] = {limit, limit};
    if (replacement) {
        uint64_t requested[2];
        if (!user_range(replacement, sizeof(requested), false))
            return -LINUX_EFAULT;
        memcpy(requested, (const void *)replacement, sizeof(requested));
        if (requested[0] > requested[1])
            return -LINUX_EINVAL;
        if (requested[0] != limit || requested[1] != limit)
            return -LINUX_EPERM;
    }
    if (out) {
        if (!user_range(out, sizeof(limits), true))
            return -LINUX_EFAULT;
        memcpy((void *)out, limits, sizeof(limits));
    }
    return 0;
}

static long linux_setpgid(int32_t pid, int32_t group)
{
    struct process *leader = linux_process(current);
    if (group < 0)
        return -LINUX_EINVAL;
    struct process *target = pid > 0 ? find_process(pid) : pid ? NULL : leader;
    if (!target || target->thread_leader || (target != leader && target->parent != leader->pid))
        return -LINUX_ESRCH;
    if (target->session != leader->session || target->session == target->pid)
        return -LINUX_EPERM;
    if (target != leader && target->linux_execed)
        return -LINUX_EACCES;

    uint64_t new_group = group ? (uint64_t)group : target->pid;
    if (new_group == target->group)
        return 0;
    /* A new foreground job returns the terminal to its parent group's shell. */
    uint64_t owner = target->parent;
    if (new_group != target->pid) {
        bool found = false;
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            const struct process *member = &processes[i];
            if (member->pid && member->group == new_group && member->session == leader->session) {
                owner = member->group_owner;
                found = true;
                break;
            }
        }
        if (!found)
            return -LINUX_EPERM;
    }

    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *task = &processes[i];
        if (task->pid && linux_process(task) == target) {
            task->group = new_group;
            task->group_owner = owner;
        }
    }
    return 0;
}

static bool linux_kill_target(const struct process *target, const struct process *caller,
                              int32_t selector)
{
    if (!target->pid)
        return false;
    if (selector > 0)
        return target->pid == (uint64_t)selector;
    if (target->thread_leader)
        return false;
    if (selector == -1)
        return target != caller && target->pid != 1;
    uint64_t group = selector ? (uint64_t)-(int64_t)selector : caller->group;
    return target->group == group;
}

static long linux_kill(int32_t selector, unsigned signal, bool thread)
{
    if (signal > 64 || (thread && selector <= 0))
        return -LINUX_EINVAL;
    const struct process *leader = linux_process(current);
    bool found = false, denied = false;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *target = &processes[i];
        if (!linux_kill_target(target, leader, selector))
            continue;
        struct process *process = linux_process(target);
        bool foreign_uid = leader->uid.effective &&
            leader->uid.effective != process->uid.real && leader->uid.effective != process->uid.saved &&
            leader->uid.real != process->uid.real && leader->uid.real != process->uid.saved;
        if (foreign_uid ||
            (signal && (process->abi != PROGRAM_LINUX || process->pid == 1 || process->pid == service_manager))) {
            denied = true;
            continue;
        }
        found = true;
        if (signal && !process->exited)
            linux_queue_signal(process, thread ? target : NULL, signal);
    }
    return found ? 0 : denied ? -LINUX_EPERM : -LINUX_ESRCH;
}

struct linux_timeval { int64_t seconds, microseconds; };
struct linux_itimerval { struct linux_timeval interval, remaining; };

static bool linux_timeval_ticks(struct linux_timeval value, uint64_t *ticks)
{
    if (value.seconds < 0 || value.microseconds < 0 || value.microseconds >= 1000000)
        return false;
    uint64_t hz = timer_frequency();
    uint64_t fraction = ((uint64_t)value.microseconds * hz + 999999) / 1000000;
    *ticks = (uint64_t)value.seconds > (UINT64_MAX - fraction) / hz ?
             UINT64_MAX : (uint64_t)value.seconds * hz + fraction;
    return true;
}

static struct linux_timeval linux_ticks_timeval(uint64_t ticks)
{
    uint64_t hz = timer_frequency();
    return (struct linux_timeval){ticks / hz, (ticks % hz) * 1000000 / hz};
}

static long linux_itimer(unsigned which, bool set, uintptr_t replacement, uintptr_t out)
{
    if (which)
        return -LINUX_EINVAL; /* ITIMER_REAL */
    if ((!set || out) && !user_range(out, sizeof(struct linux_itimerval), true))
        return -LINUX_EFAULT;

    uint64_t interval = 0, remaining = 0;
    if (set && replacement) {
        struct linux_itimerval timer;
        if (!user_range(replacement, sizeof(timer), false))
            return -LINUX_EFAULT;
        memcpy(&timer, (void *)replacement, sizeof(timer));
        if (!linux_timeval_ticks(timer.interval, &interval) ||
            !linux_timeval_ticks(timer.remaining, &remaining))
            return -LINUX_EINVAL;
    }

    struct process *leader = linux_process(current);
    uint64_t now = timer_ticks();
    if (out) {
        uint64_t left = leader->alarm_deadline > now ? leader->alarm_deadline - now : 0;
        const struct linux_itimerval timer = {
            linux_ticks_timeval(leader->alarm_interval), linux_ticks_timeval(left),
        };
        memcpy((void *)out, &timer, sizeof(timer));
    }
    if (set) {
        leader->alarm_interval = remaining ? interval : 0;
        leader->alarm_deadline = !remaining ? 0 : remaining > UINT64_MAX - now ? UINT64_MAX :
                                 now + remaining;
    }
    return 0;
}

static long linux_supplementary_groups(struct process *leader, bool set, int32_t count,
                                       uintptr_t groups)
{
    struct supplementary_groups *list = &leader->supplementary_groups;
    if (count < 0 || (set && count > LINUX_GROUPS_MAX))
        return -LINUX_EINVAL;
    if (set) {
        if (leader->uid.effective)
            return -LINUX_EPERM;
        size_t bytes = count * sizeof(list->ids[0]);
        if (bytes && !user_range(groups, bytes, false))
            return -LINUX_EFAULT;
        if (bytes)
            memcpy(list->ids, (const void *)groups, bytes);
        list->count = count;
        return 0;
    }

    if (!count)
        return list->count;
    if ((unsigned)count < list->count)
        return -LINUX_EINVAL;
    size_t bytes = list->count * sizeof(list->ids[0]);
    if (bytes && !user_range(groups, bytes, true))
        return -LINUX_EFAULT;
    if (bytes)
        memcpy((void *)groups, list->ids, bytes);
    return list->count;
}

static bool matching_id(const struct process_ids *ids, uint32_t id)
{
    return id == ids->real || id == ids->effective || id == ids->saved;
}

static long linux_set_id(struct process_ids *ids, uint32_t id, bool privileged)
{
    if (id == UINT32_MAX)
        return -LINUX_EINVAL;
    if (privileged)
        *ids = (struct process_ids){id, id, id};
    else if (id == ids->real || id == ids->saved)
        ids->effective = id;
    else
        return -LINUX_EPERM;
    return 0;
}

static long linux_set_re_ids(struct process_ids *ids, uint32_t real, uint32_t effective,
                              bool privileged)
{
    if (!privileged &&
        ((real != UINT32_MAX && real != ids->real && real != ids->effective) ||
         (effective != UINT32_MAX && !matching_id(ids, effective))))
        return -LINUX_EPERM;
    bool save = real != UINT32_MAX || (effective != UINT32_MAX && effective != ids->real);
    if (real != UINT32_MAX)
        ids->real = real;
    if (effective != UINT32_MAX)
        ids->effective = effective;
    if (save)
        ids->saved = ids->effective;
    return 0;
}

static long linux_set_res_ids(struct process_ids *ids, uint32_t real, uint32_t effective,
                               uint32_t saved, bool privileged)
{
    if (!privileged &&
        ((real != UINT32_MAX && !matching_id(ids, real)) ||
         (effective != UINT32_MAX && !matching_id(ids, effective)) ||
         (saved != UINT32_MAX && !matching_id(ids, saved))))
        return -LINUX_EPERM;
    if (real != UINT32_MAX)
        ids->real = real;
    if (effective != UINT32_MAX)
        ids->effective = effective;
    if (saved != UINT32_MAX)
        ids->saved = saved;
    return 0;
}

static long linux_get_res_ids(const struct process_ids *ids, const uint64_t addresses[3])
{
    const uint32_t values[] = {ids->real, ids->effective, ids->saved};
    for (unsigned i = 0; i < 3; ++i) {
        if (!user_range(addresses[i], sizeof(values[i]), true))
            return -LINUX_EFAULT;
        memcpy((void *)addresses[i], &values[i], sizeof(values[i]));
    }
    return 0;
}

static long audio_call(unsigned pid, unsigned long operation, uintptr_t samples,
                       unsigned long frames, uint64_t presentation)
{
    if (operation == SOLIN_AUDIO_STATUS)
        return audio_status(pid);
    if (operation == SOLIN_AUDIO_RESET)
        return audio_reset(pid);
    if (operation == SOLIN_AUDIO_WRITE_AFTER && presentation <= SOLIN_AUDIO_MAX_DELAY_MS) {
        presentation += uptime_millis();
    } else if (operation == SOLIN_AUDIO_WRITE) {
        presentation = 0;
    } else if (operation != SOLIN_AUDIO_WRITE_AT) {
        return SOLIN_FILE_INVALID;
    }
    if (!frames || frames > SOLIN_AUDIO_MAX_FRAMES || (samples & 1) ||
        !user_range(samples, frames * SOLIN_AUDIO_CHANNELS * sizeof(int16_t), false))
        return SOLIN_FILE_INVALID;
    return audio_write(pid, (const int16_t *)samples, (unsigned)frames, presentation);
}

static long linux_runtime_call(struct user_context *frame)
{
    const uint64_t *a = frame->x;
    struct process *leader = linux_process(current);
    switch (a[8]) {
    case SOLIN_LINUX_SYS_AUDIO:
        return audio_call(leader->pid, a[0], a[1], a[2], a[3]);
    case LINUX_SYS_SET_TID_ADDRESS:
        current->clear_tid = a[0];
        return current->pid;
    case LINUX_SYS_FUTEX: return linux_futex(a);
    case LINUX_SYS_UNAME: return linux_uname(a[0]);
    case LINUX_SYS_GETRLIMIT:
        return a[1] ? linux_prlimit(0, a[0], 0, a[1]) : -LINUX_EFAULT;
    case LINUX_SYS_PRLIMIT64: return linux_prlimit(a[0], a[1], a[2], a[3]);
    case LINUX_SYS_PRCTL:
        // Solin has no process tracing or core dumps and always runs undumpable.
        if (a[0] == LINUX_PR_GET_DUMPABLE || (a[0] == LINUX_PR_SET_DUMPABLE && a[1] == 0))
            return 0;
        return -LINUX_EINVAL;
    case LINUX_SYS_GETPID:
        return leader->pid;
    case LINUX_SYS_GETTID:
        return current->pid;
    case LINUX_SYS_GETPPID:
        return leader->parent;
    case LINUX_SYS_KILL:
    case LINUX_SYS_TKILL:
        return linux_kill(a[0], a[1], a[8] == LINUX_SYS_TKILL);
    case LINUX_SYS_SETPGID:
        return linux_setpgid(a[0], a[1]);
    case LINUX_SYS_GETPGID: {
        int32_t pid = a[0];
        const struct process *process = pid > 0 ? find_process(pid) : pid ? NULL : leader;
        return process ? (long)process->group : -LINUX_ESRCH;
    }
    case LINUX_SYS_GETSID: {
        int32_t pid = a[0];
        const struct process *process = pid > 0 ? find_process(pid) : pid ? NULL : leader;
        return process ? (long)process->session : -LINUX_ESRCH;
    }
    case LINUX_SYS_SETSID: {
        if (group_active(leader->pid))
            return -LINUX_EPERM;
        uint64_t group = leader->group;
        uint64_t terminal = leader->terminal_id;
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            struct process *task = &processes[i];
            if (!task->pid || linux_process(task) != leader)
                continue;
            task->group = task->session = leader->pid;
            task->group_owner = 0;
            task->terminal_id = 0;
            task->terminal_raw = false;
        }
        if (terminal)
            release_pty_foreground(terminal, group);
        else
            release_foreground(group);
        return leader->session;
    }
    case LINUX_SYS_GETUID: return leader->uid.real;
    case LINUX_SYS_GETEUID: return leader->uid.effective;
    case LINUX_SYS_GETGID: return leader->gid.real;
    case LINUX_SYS_GETEGID: return leader->gid.effective;
    case LINUX_SYS_SETUID: return linux_set_id(&leader->uid, a[0], !leader->uid.effective);
    case LINUX_SYS_SETGID: return linux_set_id(&leader->gid, a[0], !leader->uid.effective);
    case LINUX_SYS_SETREUID:
        return linux_set_re_ids(&leader->uid, a[0], a[1], !leader->uid.effective);
    case LINUX_SYS_SETREGID:
        return linux_set_re_ids(&leader->gid, a[0], a[1], !leader->uid.effective);
    case LINUX_SYS_SETRESUID:
        return linux_set_res_ids(&leader->uid, a[0], a[1], a[2], !leader->uid.effective);
    case LINUX_SYS_SETRESGID:
        return linux_set_res_ids(&leader->gid, a[0], a[1], a[2], !leader->uid.effective);
    case LINUX_SYS_GETRESUID: return linux_get_res_ids(&leader->uid, a);
    case LINUX_SYS_GETRESGID: return linux_get_res_ids(&leader->gid, a);
    case LINUX_SYS_GETGROUPS:
    case LINUX_SYS_SETGROUPS:
        return linux_supplementary_groups(leader, a[8] == LINUX_SYS_SETGROUPS, a[0], a[1]);
    case LINUX_SYS_RT_SIGACTION:
        return linux_sigaction(a[0], a[1], a[2], a[3]);
    case LINUX_SYS_RT_SIGPROCMASK:
        return linux_sigmask(a[0], a[1], a[2], a[3]);
    case LINUX_SYS_RT_SIGRETURN:
        if (!current->in_signal_handler)
            return -LINUX_EINVAL;
        current->in_signal_handler = false;
        current->linux_signal_mask = current->signal_return_mask;
        *frame = current->signal_return;
        return frame->x[0];
    case LINUX_SYS_IOCTL:
        return linux_terminal_ioctl((int)a[0], a[1], a[2]);
    case LINUX_SYS_SOCKET:
    case LINUX_SYS_SOCKETPAIR:
    case LINUX_SYS_BIND:
    case LINUX_SYS_LISTEN:
    case LINUX_SYS_ACCEPT:
    case LINUX_SYS_ACCEPT4:
    case LINUX_SYS_CONNECT:
    case LINUX_SYS_GETSOCKNAME:
    case LINUX_SYS_GETPEERNAME:
    case LINUX_SYS_SENDTO:
    case LINUX_SYS_RECVFROM:
    case LINUX_SYS_SETSOCKOPT:
    case LINUX_SYS_GETSOCKOPT:
        return fd_linux_socket_syscall(&leader->descriptors, leader->cwd, leader->umask, a[8], a);
    case LINUX_SYS_EPOLL_CREATE1:
        return fd_linux_epoll_create(&leader->descriptors, a[0]);
    case LINUX_SYS_EVENTFD2:
        return fd_linux_eventfd(&leader->descriptors, a[0], a[1]);
    case LINUX_SYS_EPOLL_CTL:
        return fd_linux_epoll_ctl(&leader->descriptors, a[0], a[1], a[2], a[3]);
    case LINUX_SYS_EPOLL_PWAIT:
        return linux_epoll_pwait(a);
    case LINUX_SYS_PPOLL:
        return linux_ppoll(a);
    case LINUX_SYS_PSELECT6:
        return linux_pselect(a);
    case LINUX_SYS_NANOSLEEP:
        return linux_nanosleep(a[0], a[1]);
    case LINUX_SYS_GETITIMER:
        return linux_itimer(a[0], false, 0, a[1]);
    case LINUX_SYS_SETITIMER:
        return linux_itimer(a[0], true, a[1], a[2]);
    case LINUX_SYS_GETRANDOM:
        return linux_getrandom(a[0], a[1], a[2]);
    case LINUX_SYS_CLOCK_GETTIME: {
        uint64_t ts[2];
        if (a[0] == 0) {
            ts[0] = wall_seconds();
            ts[1] = 0;
        } else if (a[0] == 1) {
            uint64_t ticks = timer_ticks(), frequency = timer_frequency();
            ts[0] = ticks / frequency;
            ts[1] = (ticks % frequency) * 1000000000ul / frequency;
        } else
            return -LINUX_EINVAL;
        if (!user_range(a[1], sizeof(ts), true))
            return -LINUX_EFAULT;
        memcpy((void *)a[1], ts, sizeof(ts));
        return 0;
    }
    default:
        return -LINUX_ENOSYS;
    }
}

static long linux_dispatch(struct user_context *frame)
{
    struct process *leader = linux_process(current);
    uint64_t call = frame->x[8];
    bool tty_read = call == LINUX_SYS_READ || call == LINUX_SYS_READV;
    bool tty_write = call == LINUX_SYS_WRITE || call == LINUX_SYS_WRITEV;
    if ((tty_read || tty_write) && frame->x[2]) {
        struct pty *terminal = fd_pty_end(&leader->descriptors, frame->x[0], false);
        if (pty_is_linux(terminal) && (tty_read || (pty_get_termios(terminal).lflag & LINUX_TOSTOP))) {
            long result = linux_tty_job_check(terminal, tty_read ? LINUX_SIGTTIN : LINUX_SIGTTOU);
            if (result)
                return result;
        }
    }
    switch (call) {
    case LINUX_SYS_BRK:
        return linux_brk(frame->x[0]);
    case LINUX_SYS_MMAP:
        return linux_mmap(frame->x[0], frame->x[1], frame->x[2], frame->x[3], frame->x[4], frame->x[5]);
    case LINUX_SYS_MPROTECT:
        return linux_mprotect(frame->x[0], frame->x[1], frame->x[2]);
    case LINUX_SYS_MUNMAP:
        return linux_munmap(frame->x[0], frame->x[1]);
    case LINUX_SYS_RENAMEAT: {
        struct path source, destination;
        long error = linux_disk_path(&leader->descriptors, leader->cwd, (int)frame->x[0],
                                     frame->x[1], &source, false);
        if (error < 0)
            return error;
        error = linux_disk_path(&leader->descriptors, leader->cwd, (int)frame->x[2],
                                frame->x[3], &destination, false);
        if (error < 0)
            return error;
        error = linux_mutation_access(&source);
        if (error < 0)
            return error;
        error = linux_mutation_access(&destination);
        if (error < 0)
            return error;
        if (source.parent != destination.parent && store_directory(source.slot) &&
            !linux_store_access(source.slot, 2, true))
            return -LINUX_EACCES;
        return linux_file_result(file_rename_paths(&source, &destination));
    }
    case LINUX_SYS_UMASK: {
        unsigned previous = leader->umask;
        leader->umask = frame->x[0] & 0777;
        return previous;
    }
    case LINUX_SYS_CLONE:
        return linux_clone(frame);
    case LINUX_SYS_EXECVE:
        return linux_execve(frame);
    case LINUX_SYS_WAIT4:
        return linux_wait4(frame->x[0], frame->x[1], frame->x[2], frame->x[3]);
    case LINUX_SYS_EXIT:
        linux_exit_thread(current, frame->x[0] & 255);
        return 0;
    case LINUX_SYS_EXIT_GROUP:
        finish(current, frame->x[0] & 255);
        return 0;
    default: {
        long result = linux_files_syscall(&leader->descriptors, &leader->cwd, leader->umask,
                                          frame->x[8],
                                          frame->x, process_terminal_input(current));
        return result == -LINUX_ENOSYS ? linux_runtime_call(frame) : result;
    }
    }
}

uint32_t user_gpu_session(bool compositor)
{
    return gpu_stream_session(current - processes, compositor);
}

static long dispatch(struct user_context *frame)
{
    if (current->abi == PROGRAM_LINUX) {
        uint64_t call = frame->x[8], flags = frame->x[3];
        long result = linux_dispatch(frame);
        if (result == -LINUX_EPIPE &&
            (call == LINUX_SYS_WRITE || call == LINUX_SYS_WRITEV ||
             (call == LINUX_SYS_SENDTO && !(flags & LINUX_MSG_NOSIGNAL)) ||
             (call == LINUX_SYS_SENDMSG && !(frame->x[2] & LINUX_MSG_NOSIGNAL))))
            linux_queue_signal(linux_process(current), current, LINUX_SIGPIPE);
        return result;
    }
    /* Native calls can manage services, devices and the raw filesystem. */
    if (current->uid.effective)
        return -LINUX_EPERM;

    unsigned long call = frame->x[8];
    uintptr_t a0 = frame->x[0], a1 = frame->x[1], a2 = frame->x[2], a3 = frame->x[3];

    switch (call) {
    case SOLIN_SYS_WINDOW:
        return window_syscall(a0, a1, a2, a3);
    case SOLIN_SYS_GPU_STREAM:
        if (a0 > 4 || (a0 == 4 && !window_manager_owns(current->pid)) ||
            ((a0 == 1 || a0 == 2) && (!a2 || !user_range(a1, a2, a0 == 2))))
            return SOLIN_FILE_INVALID;
        return gpu_stream_io(current - processes, a0, (void *)a1, a2);
    case SOLIN_SYS_AUDIO:
        return audio_call(current->pid, a0, a1, a2, a3);
    case SOLIN_SYS_DISPLAY_SIZE: {
        struct solin_display_size size;
        if (!user_range(a0, sizeof(size), true))
            return SOLIN_DISPLAY_INVALID;
        int result = display_dimensions(&size);
        if (!result)
            memcpy((void *)a0, &size, sizeof(size));
        return result;
    }
    case SOLIN_SYS_DISPLAY_FRAME: {
        if (!window_manager_owns(current->pid))
            return SOLIN_DISPLAY_INVALID;
        /* AArch64 passes unsigned arguments in the low 32 bits. The compiler
           can leave packed struct fields above them when forwarding a rect. */
        unsigned operation = a0;
        if (operation == SOLIN_DISPLAY_FRAME_ABORT) {
            display_frame_abort();
            return 0;
        }
        if (operation == SOLIN_DISPLAY_FRAME_COMMIT)
            return display_frame_commit();
        if (operation != SOLIN_DISPLAY_FRAME_BEGIN)
            return SOLIN_DISPLAY_INVALID;
        return display_frame_begin(a1, a2, a3, frame->x[4]);
    }
    case SOLIN_SYS_DISPLAY_PRESENT: {
        if (!window_display_allowed(current->pid))
            return SOLIN_DISPLAY_INVALID;
        struct solin_display_size size;
        if (display_dimensions(&size) < 0)
            return SOLIN_DISPLAY_UNAVAILABLE;
        uintptr_t pixels = frame->x[4], stride = frame->x[5];
        if (!a2 || !a3 || a0 >= size.width || a1 >= size.height ||
            a2 > size.width - a0 || a3 > size.height - a1 ||
            stride < a2 || stride > UINT32_MAX || (pixels & 3))
            return SOLIN_DISPLAY_INVALID;
        size_t bytes = ((a3 - 1) * stride + a2) * sizeof(uint32_t);
        if (!user_range(pixels, bytes, false))
            return SOLIN_DISPLAY_INVALID;
        return display_draw(a0, a1, a2, a3, (const uint32_t *)pixels, stride);
    }
    case SOLIN_SYS_GUI_INPUT: {
        if (!window_display_allowed(current->pid))
            return SOLIN_DISPLAY_INVALID;
        solin_gui_event_t event;
        if (!user_range(a0, sizeof(event), true))
            return SOLIN_DISPLAY_INVALID;
        int result = gui_input_next(&event);
        if (result > 0)
            memcpy((void *)a0, &event, sizeof(event));
        return result ? result : SOLIN_FD_BLOCKED;
    }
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
                          process_terminal_input(current));
    case SOLIN_SYS_FD_OPEN:
    case SOLIN_SYS_FD_READ:
    case SOLIN_SYS_FD_WRITE:
    case SOLIN_SYS_FD_CLOSE:
    case SOLIN_SYS_FD_PIPE:
    case SOLIN_SYS_FD_SIZE:
    case SOLIN_SYS_FD_NONBLOCK:
    case SOLIN_SYS_FD_ISATTY:
        return fd_syscall(&current->descriptors, call, a0, a1, a2, process_terminal_input(current));
    case SOLIN_SYS_PTY_OPEN: {
        int pair[2];
        if (!a1 || !a2 || a1 > UINT16_MAX || a2 > UINT16_MAX || !user_range(a0, sizeof(pair), true))
            return SOLIN_FILE_INVALID;
        long result = fd_pty(&current->descriptors, pair, a1, a2);
        if (!result)
            memcpy((void *)a0, pair, sizeof(pair));
        return result;
    }
    case SOLIN_SYS_PTY_RESIZE: {
        struct pty *terminal = fd_pty_end(&current->descriptors, a0, true);
        if (!terminal)
            return SOLIN_FD_BAD_FD;
        if (!a1 || !a2 || a1 > UINT16_MAX || a2 > UINT16_MAX)
            return SOLIN_FILE_INVALID;
        const uint16_t size[4] = {a1, a2, 0, 0};
        pty_set_size(terminal, size);
        return 0;
    }
    case SOLIN_SYS_PTY_READ:
        return process_pty_read(a0, a1, a2, a3);
    case SOLIN_SYS_SERVICE_LISTENS:
        return service_listener(a0, a1, a2 != 0);
    case SOLIN_SYS_PROCESS_ALARM: {
        if (a0 > UINT32_MAX)
            return SOLIN_FILE_INVALID;
        uint64_t ticks = (a0 / 1000) * timer_frequency() + ((a0 % 1000) * timer_frequency() + 999) / 1000;
        current->alarm_deadline = a0 ? timer_ticks() + ticks : 0;
        return 0;
    }
    case SOLIN_SYS_PROCESS_DELAY: {
        if (a0 > UINT32_MAX)
            return SOLIN_FILE_INVALID;
        uint64_t now = uptime_millis();
        if (!current->delay_deadline)
            current->delay_deadline = now + a0;
        if (now < current->delay_deadline)
            return SOLIN_FD_BLOCKED;
        current->delay_deadline = 0;
        return 0;
    }
    case SOLIN_SYS_FD_WAIT: {
        unsigned reads = a0, writes = a1, timeout = a2;
        if ((reads | writes) >> SOLIN_FD_MAX)
            return SOLIN_FILE_INVALID;
        uint64_t now = uptime_millis();
        if (!current->delay_deadline)
            current->delay_deadline = now + timeout;
        bool ready = native_fd_ready(current, reads, writes);
        if (!ready && now < current->delay_deadline)
            return SOLIN_FD_BLOCKED;
        current->delay_deadline = 0;
        return ready;
    }
    case SOLIN_SYS_ALLOC:
        return user_allocate(a0);
    case SOLIN_SYS_ALLOC_ARENA:
        return user_allocate_arena(a0);
    case SOLIN_SYS_FILE_READ:
    case SOLIN_SYS_FILE_WRITE:
    case SOLIN_SYS_FILE_COPY:
    case SOLIN_SYS_SERVICE_ARCHIVE_WRITE:
    case SOLIN_SYS_DIR_ENTRY:
    case SOLIN_SYS_RENAME:
    case SOLIN_SYS_RENAME_IF:
    case SOLIN_SYS_FS_CHECK:
    case SOLIN_SYS_FILE_STAT:
    case SOLIN_SYS_FILE_STAT_LONG:
    case SOLIN_SYS_MKDIR:
    case SOLIN_SYS_REMOVE:
    case SOLIN_SYS_TOUCH:
    case SOLIN_SYS_PKG_INSTALL:
    case SOLIN_SYS_PKG_REMOVE:
    case SOLIN_SYS_PKG_LIST:
    case SOLIN_SYS_PKG_SERVICE_CLOSURE:
    case SOLIN_SYS_PKG_INSTALL_BATCH:
    case SOLIN_SYS_PKG_REMOVE_CHECKED:
    case SOLIN_SYS_PKG_RESTORE_INSTALL:
    case SOLIN_SYS_PKG_TRIAL_INSTALL:
    case SOLIN_SYS_PKG_TRIAL_FINISH:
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
    case SOLIN_SYS_UPTIME_MS:
        return uptime_millis();
    case SOLIN_SYS_SERVICE_CALL:
        return service_call(a0, a1);
    case SOLIN_SYS_SERVICE_CONTROL:
        return service_control(a0, a1, a2, a3);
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
static bool handle_user_trap(struct user_context *frame, bool irq)
{
    if (irq) {
        acknowledge_irq();
        current->context = *frame;
        return false;
    }

    uint64_t syndrome = arch_exception_syndrome();
    if ((syndrome >> 26) != 0x15 || (syndrome & 0xffff) != 0) {
        static const char message[] = "Program stopped on a user exception.\n";
        if (current->service_root)
            fd_write(&linux_process(current)->descriptors, 2, message, sizeof(message) - 1);
        else
            console_print(message);
        if (current->abi == PROGRAM_LINUX)
            current->termination_signal = 11; /* SIGSEGV */
        finish(current, -1);
        return false;
    }

    long result = dispatch(frame);
    fd_linux_epoll_refresh();
    if (!current->pid || current->exited || current->leader_exited)
        return false;
    /* A foreground shell started by init has reached its terminal read loop.
       This also works with shells installed by earlier Solin releases. */
    if (current->abi != PROGRAM_LINUX && (result > 0 || result == SOLIN_FD_BLOCKED) &&
        (frame->x[8] == SOLIN_SYS_CONSOLE_READ ||
         (frame->x[8] == SOLIN_SYS_FD_READ && frame->x[0] == 0)) &&
        current->parent == 1 && !strcmp(current->name, "sh") && process_terminal_foreground() &&
        fd_syscall(&current->descriptors, SOLIN_SYS_FD_ISATTY, 0, 0, 0, true) == 1)
        kernel_boot_shell_ready(false);
    if (result == SOLIN_FD_BLOCKED || result == PROCESS_WAIT_BLOCKED) {
        current->blocked = true;
        ++current->voluntary_switches;
        current->context = *frame;
        return false;
    }
    frame->x[0] = result;
    return deliver_linux_signal(frame);
}

bool user_trap(struct user_context *frame, bool irq)
{
    struct cpu_state *cpu = cpu_local();
    uint64_t entered_at = timer_ticks();
    lock_kernel();
    uint64_t user_ticks = entered_at - cpu->resumed_at;
    current->user_ticks += user_ticks;
    cpu->user_ticks += user_ticks;
    if (irq)
        ++current->involuntary_switches;

    struct process *leader = linux_process(current);
    bool resume = false;
    if (leader->exit_pending) {
        if (irq)
            acknowledge_irq();
        finish(leader, leader->status);
    } else {
        resume = handle_user_trap(frame, irq);
    }
    uint64_t leaving_at = timer_ticks();
    current->system_ticks += leaving_at - entered_at;
    cpu->resumed_at = leaving_at;
    if (resume)
        unlock_kernel();
    return resume;
}

static bool linux_waiting_for_signal(const struct process *p)
{
    if (p->linux_wait.active)
        return linux_pending(p, p->linux_wait.signal_mask) != 0;
    return (linux_pending(p, p->linux_signal_mask) & ~SIGNAL_BIT(LINUX_SIGCHLD)) != 0;
}

static bool blocked_ready(struct process *p)
{
    bool console_input = process_terminal_input(p);
    if (p->abi == PROGRAM_LINUX) {
        struct fd_table *descriptors = &linux_process(p)->descriptors;
        if (p->vfork_child)
            return false;
        if (linux_waiting_for_signal(p))
            return true;
        if (p->context.x[8] == LINUX_SYS_FUTEX)
            return p->linux_wait.futex_woken || linux_wait_expired(p);
        if (p->context.x[8] == LINUX_SYS_PPOLL)
            return linux_wait_expired(p) || linux_poll_events(p, p->context.x[1]);
        if (p->context.x[8] == LINUX_SYS_EPOLL_PWAIT)
            return linux_wait_expired(p) || fd_linux_epoll_ready(descriptors, p->context.x[0]);
        if (p->context.x[8] == LINUX_SYS_PSELECT6)
            return linux_wait_expired(p) || linux_select_events(p, NULL);
        if (p->context.x[8] == LINUX_SYS_FLOCK)
            return fd_linux_flock_ready(descriptors, (int)p->context.x[0], p->context.x[1]);
        if (p->context.x[8] == LINUX_SYS_NANOSLEEP)
            return linux_wait_expired(p);
        if (p->context.x[8] == LINUX_SYS_IOCTL) {
            int fd = p->context.x[0];
            struct pty *terminal = fd_pty_end(descriptors, fd, false);
            if (!terminal)
                terminal = fd_pty_end(descriptors, fd, true);
            return !pty_output_pending(terminal);
        }
        if (p->context.x[8] == LINUX_SYS_WAIT4) {
            bool has_child;
            return linux_wait_child(p, p->context.x[0], p->context.x[2], &has_child) || !has_child;
        }
        return fd_linux_socket_ready(descriptors, p->context.x[8], (int)p->context.x[0]) ||
               linux_files_ready(descriptors, p->context.x[8], (int)p->context.x[0],
                                 console_input);
    }

    switch (p->context.x[8]) {
    case SOLIN_SYS_PROCESS_DELAY:
        return uptime_millis() >= p->delay_deadline;
    case SOLIN_SYS_FD_WAIT:
        return uptime_millis() >= p->delay_deadline ||
               native_fd_ready(p, p->context.x[0], p->context.x[1]);
    case SOLIN_SYS_WINDOW:
        return window_ready(p->pid, p->context.x[0], p->context.x[1]);
    case SOLIN_SYS_GUI_INPUT:
        return !window_display_allowed(p->pid) || gui_input_ready();
    case SOLIN_SYS_PTY_READ:
        return uptime_millis() >= p->pty_deadline ||
               fd_ready(&p->descriptors, p->context.x[0], false, false);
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
        return wait_child(p, p->context.x[0], 0, &has_child) || !has_child;
    }
    case SOLIN_SYS_SERVICE_LISTENS:
        return service_listener(p->context.x[0], p->context.x[1], true) != SOLIN_FD_BLOCKED;
    case SOLIN_SYS_SERVICE_CALL:
        return !service_manager_ready || p->service_request == SERVICE_REQUEST_REPLIED ||
               uptime_millis() >= p->service_deadline;
    case SOLIN_SYS_SERVICE_CONTROL:
        if (p->context.x[0] == SOLIN_SERVICE_WAIT_READY)
            return service_ready_changed(p->context.x[1]) || uptime_millis() >= p->service_deadline;
        return service_event(p, p->context.x[2], p->context.x[3]) || service_next_client();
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

static void expire_process_alarm(struct process *process)
{
    if (!process->pid || process->exited || !process->alarm_deadline)
        return;
    uint64_t now = timer_ticks();
    if (now < process->alarm_deadline)
        return;
    if (process->abi != PROGRAM_LINUX) {
        finish(process, SOLIN_PROCESS_TIMED_OUT);
        return;
    }

    uint64_t interval = process->alarm_interval;
    if (interval) {
        uint64_t next = interval - (now - process->alarm_deadline) % interval;
        process->alarm_deadline = next > UINT64_MAX - now ? UINT64_MAX : now + next;
    } else {
        process->alarm_deadline = 0;
    }
    linux_queue_signal(process, NULL, LINUX_SIGALRM);
}

/* Keep the normal scheduler quantum, but honor an earlier native sleep
 * deadline. Short waits for an asynchronous graphics transfer otherwise
 * cost a whole 10 ms quantum for each ring refill. */
static void arm_scheduler_timer(void)
{
    uint64_t now = uptime_millis();
    unsigned delay = 10;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (!p->pid || p->exited || !p->blocked || !p->delay_deadline)
            continue;
        uint64_t remaining = p->delay_deadline > now ? p->delay_deadline - now : 1;
        if (remaining < delay)
            delay = remaining;
    }
    arch_timer_arm(timer_frequency() * delay / 1000);
}

static bool process_step(void)
{
    struct cpu_state *cpu = cpu_local();
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        unsigned index = (scheduler_next + i) % SOLIN_PROCESS_MAX;
        struct process *process = &processes[index];
        expire_process_alarm(process);
        if (!process->pid || process->exited || process->leader_exited ||
            running_elsewhere(process) ||
            linux_process(process)->stop_signal ||
            (process->blocked && !blocked_ready(process)))
            continue;
        current = process;
        arch_switch_tables(process->tables->root);
        uint64_t pending = linux_pending(process, process->linux_signal_mask);
        if (process->blocked && (pending & STOP_SIGNALS)) {
            unsigned number = linux_first_signal(pending);
            if ((SIGNAL_BIT(number) & STOP_SIGNALS) &&
                !linux_process(process)->linux_sigactions[number - 1][0]) {
                deliver_linux_signal(&process->context);
                scheduler_next = (index + 1) % SOLIN_PROCESS_MAX;
                arch_switch_tables(kernel_tables.root);
                current = NULL;
                return true;
            }
        }
        if (process->blocked) {
            uint64_t entered_at = timer_ticks();
            long result = process->abi == PROGRAM_LINUX && !process->linux_wait.active &&
                          linux_waiting_for_signal(process) ? -LINUX_EINTR : dispatch(&process->context);
            fd_linux_epoll_refresh();
            process->system_ticks += timer_ticks() - entered_at;
            if (result == SOLIN_FD_BLOCKED || result == PROCESS_WAIT_BLOCKED) {
                arch_switch_tables(kernel_tables.root);
                current = NULL;
                continue;
            }
            process->context.x[0] = result;
            process->blocked = false;
        }
        scheduler_next = (index + 1) % SOLIN_PROCESS_MAX;
        if (deliver_linux_signal(&process->context)) {
            if (cpu == &cpus[0])
                console_rx_irq(console_buffer_ready());
            arm_scheduler_timer();
            cpu->resumed_at = timer_ticks();
            unlock_kernel();
            user_resume(&process->context);
            /* The trap that yielded to this scheduler reacquired the lock. */
            timer_stop();
        }
        arch_switch_tables(kernel_tables.root);
        current = NULL;
        return true;
    }
    return false;
}

static bool timed_process_pending(void)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && !p->exited && p->alarm_deadline)
            return true;
        if (!p->blocked)
            continue;
        if (p->abi == PROGRAM_LINUX) {
            if (p->linux_wait.active && p->linux_wait.deadline)
                return true;
            if (p->context.x[8] == LINUX_SYS_READ || p->context.x[8] == LINUX_SYS_READV) {
                const struct fd_table *descriptors = &p->descriptors;
                if (p->thread_leader)
                    descriptors = &p->thread_leader->descriptors;
                if (pty_timed_read(fd_pty_end(descriptors, p->context.x[0], false)))
                    return true;
            }
            continue;
        }
        unsigned long call = p->context.x[8];
        if (call == SOLIN_SYS_WINDOW || call == SOLIN_SYS_GUI_INPUT || call == SOLIN_SYS_RECVFROM_TIMEOUT ||
            call == SOLIN_SYS_PROCESS_DELAY || call == SOLIN_SYS_FD_WAIT || call == SOLIN_SYS_PTY_READ ||
            call == SOLIN_SYS_SERVICE_CALL)
            return true;
        if (call == SOLIN_SYS_SERVICE_CONTROL &&
            (p->context.x[0] == SOLIN_SERVICE_WAIT_READY || p->context.x[2]))
            return true;
    }
    return false;
}

static void process_run(bool primary)
{
    struct cpu_state *cpu = cpu_local();
    for (;;) {
        if (primary) {
            update_load_average();
            netdev_poll();
            ipv4_poll_local();
            udp_poll();
            tcp_poll();
            fd_linux_epoll_refresh();
            service_console();
            service_pty_hangups();
        }
        for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
            struct process *p = &processes[i];
            if (p->pid && p->exit_pending && !running_elsewhere(p))
                finish(p, p->status);
        }
        if (process_step())
            continue;
        bool rx = console_buffer_ready();
        if (primary)
            console_rx_irq(rx);
        if (secondary_started || !rx || netdev_present() || timed_process_pending())
            arm_scheduler_timer();
        uint64_t idle_started = timer_ticks();
        unlock_kernel();
        console_wait();
        uint64_t idle_ended = timer_ticks();
        /* Idle runs with IRQs masked. Retire the timer's pending interrupt
           here so an idle CPU does not repeatedly wake on the same IRQ. */
        if (secondary_started)
            acknowledge_irq();
        lock_kernel();
        cpu->idle_ticks += idle_ended - idle_started;
        timer_stop();
    }
}

void process_secondary(void)
{
    arch_set_cpu_local(&cpus[1]);
    user_enable_translation();
    arch_lock(&kernel_lock);
    cpus[1].started_at = timer_ticks();
    cpu_count = 2;
    process_run(false);
}

void process_boot(void)
{
    static const char *const argv[] = {"/bin/init"};
    struct solin_spawn_options options = {0};
    struct path path;
    boot_time = wall_seconds() - uptime_seconds();
    const char *error = store_lookup(argv[0], false, &path);
    if (error || spawn_program(path.slot, 1, argv, &options, argv[0]) != 1) {
        console_print("Cannot start /bin/init.\n");
        kernel_boot_shell_lost();
        console_rx_irq(false);
        for (;;)
            console_wait();
    }

    foreground_group = 1;
    cpus[0].started_at = timer_ticks() - uptime_ticks();
    arch_lock(&kernel_lock);
    /* Firmware rejects CPU 1 on a one-vCPU machine. */
    secondary_started = arch_start_secondary(SECONDARY_STACK_TOP) == 0;
    if (!secondary_started)
        arch_unlock(&kernel_lock);
    process_run(true);
}
