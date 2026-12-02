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

#define BLOCK_SIZE SOLIN_PROGRAM_WINDOW_SIZE
#define RAM_BASE 0x40000000ul
#define POOL_BASE 0x40800000ul
#define LEGACY_STACK_BASE (SOLIN_USER_TEXT + 4 * SOLIN_PAGE_SIZE)
#define LEGACY_STACK_SIZE (4 * SOLIN_PAGE_SIZE)

_Static_assert(POOL_BASE + SOLIN_PROCESS_MAX * BLOCK_SIZE <= RAM_BASE + SOLIN_RAM_MIB * 1024ul * 1024,
               "RAM configuration is too small for the process pool");

struct address_space {
    uint64_t root[512], regions[512], app[512];
};

/* This layout is also used by the exception vectors in user_entry.S. */
struct user_context {
    uint64_t x[31], sp, pc, pstate, tpidr, tpidrro;
};

_Static_assert(sizeof(struct user_context) == 288 && offsetof(struct user_context, tpidr) == 272,
               "assembly context layout");

enum service_request_state {
    SERVICE_REQUEST_NONE, SERVICE_REQUEST_QUEUED, SERVICE_REQUEST_IN_FLIGHT, SERVICE_REQUEST_REPLIED
};

struct process {
    struct user_context context;
    struct fd_table descriptors;
    uintptr_t backing, memory_base;
    struct address_space *tables;
    enum program_abi abi;
    uint64_t pid, parent, group, group_owner;
    size_t heap_used, heap_mapped, legacy_written;
    struct ipv4_ping_state ping;
    uint64_t socket_deadline, alarm_deadline;
    uint64_t service_root, service_deadline;
    unsigned cwd, executable;
    bool blocked, exited, terminal_raw, boot_shell;
    bool service_daemon;
    enum service_request_state service_request;
    int status;
    char name[NAME_SIZE];
};

static _Alignas(SOLIN_PAGE_SIZE) struct address_space kernel_tables;
static _Alignas(SOLIN_PAGE_SIZE) struct address_space process_tables[SOLIN_PROCESS_MAX];
static struct process processes[SOLIN_PROCESS_MAX];
static struct process *current;
static unsigned scheduler_next;
static uint64_t next_pid = 1, foreground_group, foreground_owner;
static uint64_t service_manager, service_lease_owner;
static bool service_lease_confirmed;
static char service_lease_name[SOLIN_SERVICE_NAME_SIZE];
static bool service_manager_ready;
static unsigned service_process_limit;

static uint8_t image[PROGRAM_MAX];

extern char exception_vectors[];
extern void user_resume(const struct user_context *context);

void user_init(void)
{
    const uint64_t normal_ram = NORMAL | INNER_SHAREABLE | ACCESSED;
    kernel_tables.root[0] = BLOCK | ACCESSED | PRIV_XN | USER_XN;
    kernel_tables.root[1] = (uintptr_t)kernel_tables.regions | TABLE_OR_PAGE;
    kernel_tables.regions[0] = RAM_BASE | BLOCK | normal_ram | USER_XN;

    /* The second RAM block is the native process window. Kernel data and backing memory
       live above it and remain privileged in every address space. */
    uintptr_t limit = POOL_BASE + SOLIN_PROCESS_MAX * BLOCK_SIZE;
    for (uintptr_t address = RAM_BASE + 2 * BLOCK_SIZE; address < limit; address += BLOCK_SIZE)
        kernel_tables.regions[(address - RAM_BASE) / BLOCK_SIZE] =
            address | BLOCK | normal_ram | PRIV_XN | USER_XN;

    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        processes[i].tables = &process_tables[i];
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

static void reset_process_tables(struct process *process, const struct program *program)
{
    struct address_space *tables = process->tables;
    process->abi = program->abi;
    process->memory_base = program->base;
    memcpy(tables->root, kernel_tables.root, sizeof(tables->root));
    memset(tables->app, 0, sizeof(tables->app));
    if (program->abi == PROGRAM_LINUX) {
        /* Split the privileged low device block around this process's EL0 window.
           High RAM still uses the shared kernel table with the native window absent. */
        tables->root[0] = (uintptr_t)tables->regions | TABLE_OR_PAGE;
        for (size_t i = 0; i < sizeof(tables->regions) / sizeof(tables->regions[0]); ++i)
            tables->regions[i] = (i * BLOCK_SIZE) | BLOCK | ACCESSED | PRIV_XN | USER_XN;
        tables->regions[program->base / BLOCK_SIZE] = (uintptr_t)tables->app | TABLE_OR_PAGE;
    } else {
        memcpy(tables->regions, kernel_tables.regions, sizeof(tables->regions));
        tables->root[1] = (uintptr_t)tables->regions | TABLE_OR_PAGE;
        tables->regions[1] = (uintptr_t)tables->app | TABLE_OR_PAGE;
    }
}

static void *backing_address(const struct process *process, uintptr_t address)
{
    return (void *)(process->backing + (address - process->memory_base));
}

static size_t round_pages(size_t bytes)
{
    return (bytes + SOLIN_PAGE_SIZE - 1) & ~(SOLIN_PAGE_SIZE - 1ul);
}

static void map_pages(struct process *process, uintptr_t start, size_t bytes, bool writable, bool executable)
{
    uint64_t flags = NORMAL | INNER_SHAREABLE | ACCESSED | TABLE_OR_PAGE | USER | PRIV_XN;
    if (!writable)
        flags |= READ_ONLY;
    if (!executable)
        flags |= USER_XN;
    memset(backing_address(process, start), 0, bytes);
    for (size_t offset = 0; offset < bytes; offset += SOLIN_PAGE_SIZE) {
        uintptr_t va = start + offset;
        process->tables->app[(va - process->memory_base) / SOLIN_PAGE_SIZE] =
            (uintptr_t)backing_address(process, va) | flags;
    }
}

bool user_range(uintptr_t address, size_t bytes, bool writable)
{
    if (!current)
        return false;
    if (!bytes)
        return true;
    uintptr_t base = current->memory_base;
    if (address < base || address - base >= BLOCK_SIZE || bytes > BLOCK_SIZE - (address - base))
        return false;

    size_t first = (address - base) / SOLIN_PAGE_SIZE;
    size_t last = (address - base + bytes - 1) / SOLIN_PAGE_SIZE;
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
        map_pages(current, SOLIN_USER_HEAP + current->heap_mapped, mapped - current->heap_mapped, true, false);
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

static void stop_service_tree(uint64_t root);

static void finish(struct process *process, int status)
{
    if (process->pid == 1 || process->boot_shell)
        kernel_boot_shell_lost();
    process->status = status;
    process->exited = true;
    process->blocked = false;
    process->service_request = SERVICE_REQUEST_NONE;
    ipv4_ping_cancel(&process->ping);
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

static void stop_service_tree(uint64_t root)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (p->pid && p->service_root && (!root || p->service_root == root) && !p->exited)
            finish(p, SOLIN_PROCESS_INTERRUPTED);
    }
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *p = &processes[i];
        if (p->pid && p->service_root && (!root || p->service_root == root))
            p->pid = 0;
    }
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
    if (pid <= 1 || pid == service_manager || !p || p->exited)
        return -1;
    finish(p, SOLIN_PROCESS_INTERRUPTED);
    return 0;
}

enum { PROCESS_WAIT_BLOCKED = -1001 };
enum { SERVICE_TIMEOUT_MS = 10000 };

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
           wait_child(manager, 0, &has_child);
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

bool process_uses_directory_tree(unsigned slot)
{
    if (slot >= FILE_COUNT)
        return false;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && !p->exited)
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
    return current->pid;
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
    if (store_package_trial_hidden(path.slot))
        return SOLIN_FILE_BUSY;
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

static uintptr_t load_linux_stack(struct process *process, const struct program *program,
                                  uintptr_t cursor, unsigned argc, const uintptr_t addresses[])
{
    enum { AUX_NULL = 0, AUX_PHDR = 3, AUX_PHENT = 4, AUX_PHNUM = 5,
           AUX_PAGESZ = 6, AUX_BASE = 7, AUX_FLAGS = 8, AUX_ENTRY = 9 };
    const uintptr_t program_headers[] = {AUX_PHDR, program->phdr, AUX_PHENT, sizeof(Elf64_Phdr),
                                         AUX_PHNUM, program->phnum};
    const uintptr_t auxv[] = {AUX_PAGESZ, SOLIN_PAGE_SIZE, AUX_BASE, 0, AUX_FLAGS, 0,
                              AUX_ENTRY, program->entry, AUX_NULL, 0};
    size_t phdr_bytes = program->phdr ? sizeof(program_headers) : 0;
    /* argc, argv[], the argv and envp terminators, then the auxiliary vector. */
    uintptr_t vectors[SOLIN_ARG_MAX + 3] = {argc};
    memcpy(vectors + 1, addresses, argc * sizeof(*addresses));
    size_t vectors_bytes = (argc + 3) * sizeof(*vectors);
    cursor = (cursor - vectors_bytes - phdr_bytes - sizeof(auxv)) & ~15ul;
    memcpy(backing_address(process, cursor), vectors, vectors_bytes);
    if (phdr_bytes)
        memcpy(backing_address(process, cursor + vectors_bytes), program_headers, phdr_bytes);
    memcpy(backing_address(process, cursor + vectors_bytes + phdr_bytes), auxv, sizeof(auxv));
    return cursor;
}

static bool load_arguments(struct process *process, const struct program *program,
                           uintptr_t top, unsigned argc, const char *const argv[])
{
    if (argc > SOLIN_ARG_MAX)
        return false;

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

    if (program->abi == PROGRAM_LINUX) {
        cursor = load_linux_stack(process, program, cursor, argc, addresses);
    } else {
        size_t argv_size = (argc + 1) * sizeof(addresses[0]);
        cursor = (cursor - argv_size) & ~15ul;
        memcpy(backing_address(process, cursor), addresses, argv_size);
        process->context.x[0] = argc;
        process->context.x[1] = cursor;
    }
    process->context.sp = cursor;
    return true;
}

static void load_segment(struct process *process, const struct program_segment *segment)
{
    if (segment->memory_size) {
        uintptr_t start = program_page_start(segment->address);
        uintptr_t end = program_page_end(segment->address + segment->memory_size);
        map_pages(process, start, end - start, segment->flags & PF_W, segment->flags & PF_X);
        memcpy(backing_address(process, segment->address), segment->data, segment->file_size);
    }
}

static long spawn_program(unsigned slot, unsigned argc, const char *const argv[],
                          const struct solin_spawn_options *options)
{
    if (slot == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (store_package_trial_blocks_program(slot))
        return SOLIN_FILE_BUSY;
    if (store_directory(slot))
        return SOLIN_FILE_IS_DIRECTORY;
    unsigned size = store_program_size(slot);
    if (!size)
        return SOLIN_PROCESS_NOT_EXECUTABLE;

    struct process *process = NULL;
    unsigned service_processes = 0;
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        struct process *candidate = &processes[i];
        if (candidate->pid && candidate->service_root)
            ++service_processes;
        if (!candidate->pid && !process)
            process = candidate;
    }
    bool supervised = (options->flags & SOLIN_SPAWN_SUPERVISED) ||
                      (current && current->service_root);
    if (!process || (supervised && service_processes >= service_process_limit))
        return SOLIN_PROCESS_FULL;

    if (!store_read_program(slot, image))
        return SOLIN_FILE_IO;
    struct program program;
    if (!program_parse(image, size, &program))
        return SOLIN_FILE_BAD_EXECUTABLE;

    reset_process_tables(process, &program);
    process->context = (struct user_context){.pc = program.entry, .pstate = 0x340};
    for (unsigned i = 0; i < program.segment_count; ++i)
        load_segment(process, &program.segments[i]);
    uintptr_t stack_base = program.abi == PROGRAM_LINUX ? program.base + BLOCK_SIZE - SOLIN_STACK_SIZE
                                                        : SOLIN_USER_STACK;
    map_pages(process, stack_base, SOLIN_STACK_SIZE, true, false);
    if (program.legacy_stack)
        map_pages(process, LEGACY_STACK_BASE, LEGACY_STACK_SIZE, true, false);
    if (!load_arguments(process, &program, stack_base + SOLIN_STACK_SIZE, argc, argv))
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
    process->service_deadline = 0;
    process->service_request = SERVICE_REQUEST_NONE;
    process->service_daemon = false;
    process->alarm_deadline = 0;
    process->ping = (struct ipv4_ping_state){0};
    process->heap_mapped = 0;
    process->legacy_written = 0;
    process->blocked = false;
    process->exited = false;
    process->terminal_raw = false;
    process->boot_shell = false;
    process->cwd = current ? current->cwd : ROOT_SLOT;
    process->executable = slot;
    process->parent = current ? current->pid : 0;
    process->pid = next_pid++;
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
    if (options.flags & ~(SOLIN_SPAWN_FOREGROUND | SOLIN_SPAWN_SAME_GROUP | SOLIN_SPAWN_SUPERVISED))
        return SOLIN_PROCESS_GROUP;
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

    result = spawn_program(path.slot, argc, argv, &options);
    if (result > 0 && current->pid == 1) {
        struct path manager;
        if (!store_lookup("/bin/svcd", false, &manager) && manager.slot == path.slot)
            find_process(result)->service_daemon = true;
    }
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

enum {
    LINUX_SYS_WRITE = 64,
    LINUX_SYS_EXIT = 93,
    LINUX_SYS_EXIT_GROUP = 94,
};

enum {
    LINUX_EIO = 5,
    LINUX_EBADF = 9,
    LINUX_EFAULT = 14,
    LINUX_EBUSY = 16,
    LINUX_ENODEV = 19,
    LINUX_EINVAL = 22,
    LINUX_ENOSPC = 28,
    LINUX_EPIPE = 32,
    LINUX_ENOSYS = 38,
    LINUX_EADDRNOTAVAIL = 99,
    LINUX_ENETDOWN = 100,
    LINUX_ENETUNREACH = 101,
    LINUX_ECONNRESET = 104,
    LINUX_ENOTCONN = 107,
    LINUX_ETIMEDOUT = 110,
    LINUX_ECONNREFUSED = 111,
};

static long linux_write(unsigned fd, uintptr_t buffer, size_t count)
{
    if (fd >= SOLIN_FD_MAX || !fd_can_write(&current->descriptors, fd))
        return -LINUX_EBADF;
    if (!user_range(buffer, count, false))
        return -LINUX_EFAULT;

    long result = fd_write(&current->descriptors, fd, (const void *)buffer, count);
    if (result >= 0 || result == SOLIN_FD_BLOCKED)
        return result;
    switch (result) {
    case SOLIN_FD_BAD_FD: return -LINUX_EBADF;
    case SOLIN_FD_BROKEN_PIPE: return -LINUX_EPIPE;
    case SOLIN_FILE_FULL: return -LINUX_ENOSPC;
    case SOLIN_FILE_BUSY: return -LINUX_EBUSY;
    case SOLIN_NET_NO_DEVICE: return -LINUX_ENODEV;
    case SOLIN_NET_INVALID: return -LINUX_EINVAL;
    case SOLIN_NET_UNREACHABLE: return -LINUX_ENETUNREACH;
    case SOLIN_NET_DOWN: return -LINUX_ENETDOWN;
    case SOLIN_NET_ADDRESS_NOT_AVAILABLE: return -LINUX_EADDRNOTAVAIL;
    case SOLIN_NET_CONNECTION_RESET: return -LINUX_ECONNRESET;
    case SOLIN_NET_NOT_CONNECTED: return -LINUX_ENOTCONN;
    case SOLIN_NET_TIMED_OUT: return -LINUX_ETIMEDOUT;
    case SOLIN_NET_CONNECTION_REFUSED: return -LINUX_ECONNREFUSED;
    default: return -LINUX_EIO;
    }
}

static long linux_dispatch(const struct user_context *frame)
{
    switch (frame->x[8]) {
    case LINUX_SYS_WRITE:
        return linux_write(frame->x[0], frame->x[1], frame->x[2]);
    case LINUX_SYS_EXIT:
    case LINUX_SYS_EXIT_GROUP:
        /* A Solin process has one thread, independent of shell job groups. */
        finish(current, frame->x[0] & 255);
        return 0;
    default:
        return -LINUX_ENOSYS;
    }
}

static long dispatch(const struct user_context *frame)
{
    if (current->abi == PROGRAM_LINUX)
        return linux_dispatch(frame);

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
    case SOLIN_SYS_FD_SIZE:
    case SOLIN_SYS_FD_ISATTY:
        return fd_syscall(&current->descriptors, call, a0, a1, a2, process_terminal_foreground());
    case SOLIN_SYS_SERVICE_LISTENS:
        return service_listener(a0, a1, a2 != 0);
    case SOLIN_SYS_PROCESS_ALARM: {
        if (a0 > UINT32_MAX)
            return SOLIN_FILE_INVALID;
        uint64_t ticks = (a0 / 1000) * timer_frequency() + ((a0 % 1000) * timer_frequency() + 999) / 1000;
        current->alarm_deadline = a0 ? timer_ticks() + ticks : 0;
        return 0;
    }
    case SOLIN_SYS_ALLOC:
        return user_allocate(a0);
    case SOLIN_SYS_FILE_READ:
    case SOLIN_SYS_FILE_WRITE:
    case SOLIN_SYS_SERVICE_ARCHIVE_WRITE:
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
bool user_trap(struct user_context *frame, bool irq)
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
            fd_write(&current->descriptors, 2, message, sizeof(message) - 1);
        else
            console_print(message);
        finish(current, -1);
        return false;
    }

    long result = dispatch(frame);
    if (!current->pid || current->exited)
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
        current->context = *frame;
        return false;
    }
    frame->x[0] = result;
    return true;
}

static bool blocked_ready(struct process *p)
{
    bool console_input = p->group == foreground_group;
    if (p->abi == PROGRAM_LINUX)
        return p->context.x[8] == LINUX_SYS_WRITE &&
               fd_ready(&p->descriptors, (unsigned)p->context.x[0], true, console_input);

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

static bool process_step(void)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        unsigned index = (scheduler_next + i) % SOLIN_PROCESS_MAX;
        struct process *process = &processes[index];
        if (process->pid && !process->exited && process->alarm_deadline &&
            timer_ticks() >= process->alarm_deadline)
            finish(process, SOLIN_PROCESS_TIMED_OUT);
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

static bool timed_process_pending(void)
{
    for (unsigned i = 0; i < SOLIN_PROCESS_MAX; ++i) {
        const struct process *p = &processes[i];
        if (p->pid && !p->exited && p->alarm_deadline)
            return true;
        if (!p->blocked || p->abi == PROGRAM_LINUX)
            continue;
        unsigned long call = p->context.x[8];
        if (call == SOLIN_SYS_RECVFROM_TIMEOUT || call == SOLIN_SYS_SERVICE_CALL)
            return true;
        if (call == SOLIN_SYS_SERVICE_CONTROL &&
            (p->context.x[0] == SOLIN_SERVICE_WAIT_READY || p->context.x[2]))
            return true;
    }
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
            if (!rx || netdev_present() || timed_process_pending())
                timer_arm();
            console_wait();
            timer_stop();
        }
    }
}
