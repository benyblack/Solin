#include "fd.h"
#include "fd_abi.h"
#include "file_syscalls.h"
#include "kernel_boot.h"
#include "linux_abi.h"
#include "linux_files.h"
#include "linux_terminal.h"
#include "procfs.h"
#include "pty.h"
#include "rng.h"
#include "solin.h"
#include "store.h"
#include "tcp.h"
#include "udp.h"
#include "user_abi.h"
#include <string.h>

enum { DESCRIPTION_COUNT = SOLIN_ADDRESS_SPACE_MAX * SOLIN_FD_MAX, PIPE_COUNT = 16, PIPE_BYTES = 4096 };
enum { LOCAL_SOCKET_PAIR_COUNT = 8 };
enum { UNIX_PATH_BYTES = 108 };
enum fd_kind {
    REGULAR, DIRECTORY, CONSOLE_IN, CONSOLE_OUT, PIPE_IN, PIPE_OUT, UDP_SOCKET, TCP_SOCKET,
    LOCAL_SOCKET, SERVICE_LOG, PROC_FILE, PROC_DIRECTORY, EPOLL, EVENTFD, PTY_MASTER, PTY_SLAVE
};

struct pipe {
    bool reader, writer;
    unsigned head, length;
    struct queued_rights *rights;
    char data[PIPE_BYTES];
};

struct service_log {
    unsigned head, length;
    char data[SOLIN_SERVICE_LOG_MAX];
};

struct epoll_watch {
    struct fd_description *target;
    struct linux_epoll_event event;
    unsigned fd, previous, pending; /* The descriptor number and open description form the key. */
    bool disabled;
};

struct epoll {
    bool used;
    unsigned next;
    struct epoll_watch watches[SOLIN_FD_MAX];
};
static struct epoll epolls[SOLIN_ADDRESS_SPACE_MAX];

struct unix_name {
    uint16_t family;
    char path[UNIX_PATH_BYTES];
};
_Static_assert(sizeof(struct unix_name) == 110, "Linux sockaddr_un layout");
struct peer_credentials {
    int32_t pid;
    uint32_t uid, gid;
};

/* Inherited descriptors retain the open description, sharing its offset or
   pipe endpoint with the parent and any other process that inherited it. */
struct fd_description {
    enum fd_kind kind;
    unsigned refs, flags;
    unsigned flock;
    union {
        struct {
            uint64_t offset;
            unsigned slot;
            struct store_metadata metadata;
            bool executable;
        } file;
        struct { uint64_t offset; procfs_node node; } proc;
        struct pipe *pipe;
        struct {
            struct pipe *input, *output;
            struct fd_description *first, *last, *next;
            unsigned slot, backlog, waiting, connect_slot;
            struct unix_name name, peer_name;
            struct peer_credentials credentials;
        } local;
        struct udp_socket *udp;
        struct tcp_socket *tcp;
        struct service_log *log;
        struct epoll *epoll;
        struct pty *pty;
        struct { uint64_t count; bool semaphore; } event;
    };
};

static struct fd_description descriptions[DESCRIPTION_COUNT];
static struct pipe pipes[PIPE_COUNT];
static struct pipe local_channels[LOCAL_SOCKET_PAIR_COUNT][2];
static struct fd_description *bound_sockets[FILE_COUNT];
static struct service_log service_logs[SOLIN_SERVICE_MAX];
static struct fd_description console_in = {.kind = CONSOLE_IN};
static struct fd_description console_out = {.kind = CONSOLE_OUT, .flags = SOLIN_FD_WRONLY};

enum { RECORD_LOCK_COUNT = DESCRIPTION_COUNT };
struct record_lock {
    const struct fd_table *owner;
    uint64_t start, end, pid; /* Half-open interval. Unlimited length ends after INT64_MAX. */
    unsigned slot;
    enum fd_lock_type type;
};
static struct record_lock record_locks[RECORD_LOCK_COUNT], updated_locks[RECORD_LOCK_COUNT];
static unsigned record_lock_count;
static const uint64_t lock_limit = (UINT64_MAX >> 1) + 1;

static void release_record_locks(const struct fd_table *owner, unsigned slot)
{
    for (unsigned i = 0; i < record_lock_count;) {
        if (record_locks[i].owner == owner && record_locks[i].slot == slot)
            record_locks[i] = record_locks[--record_lock_count];
        else
            ++i;
    }
}

static struct fd_description *lookup(const struct fd_table *table, int fd)
{
    return fd >= 0 && fd < SOLIN_FD_MAX ? table->entries[fd] : NULL;
}

static int find_fd(const struct fd_table *table, int start)
{
    for (int i = start; i < SOLIN_FD_MAX; ++i)
        if (!table->entries[i])
            return i;
    return -1;
}

static struct fd_description *find_description(unsigned start)
{
    for (unsigned i = start; i < DESCRIPTION_COUNT; ++i)
        if (!descriptions[i].refs)
            return &descriptions[i];
    return NULL;
}

static bool is_console(const struct fd_description *description)
{
    return description->kind == CONSOLE_IN || description->kind == CONSOLE_OUT;
}

static bool is_pty(const struct fd_description *description)
{
    return description->kind == PTY_MASTER || description->kind == PTY_SLAVE;
}

enum { FLOCK_SHARED = 1, FLOCK_EXCLUSIVE = 2, FLOCK_NONBLOCK = 4, FLOCK_UNLOCK = 8 };

bool fd_linux_flock_ready(const struct fd_table *table, int fd, unsigned operation)
{
    const struct fd_description *description = lookup(table, fd);
    if (!description || (description->kind != REGULAR && description->kind != DIRECTORY))
        return true;
    for (unsigned i = 0; i < DESCRIPTION_COUNT; ++i) {
        const struct fd_description *other = &descriptions[i];
        if (other != description && other->refs && other->flock &&
            other->file.slot == description->file.slot &&
            (operation == FLOCK_EXCLUSIVE || other->flock == FLOCK_EXCLUSIVE))
            return false;
    }
    return true;
}

long fd_linux_flock(const struct fd_table *table, int fd, unsigned operation)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || (description->flags & FD_PATH_ONLY))
        return -LINUX_EBADF;
    bool nonblocking = (operation & FLOCK_NONBLOCK) != 0;
    operation &= ~FLOCK_NONBLOCK;
    if (operation != FLOCK_SHARED && operation != FLOCK_EXCLUSIVE && operation != FLOCK_UNLOCK)
        return -LINUX_EINVAL;
    if (description->kind != REGULAR && description->kind != DIRECTORY)
        return -LINUX_EOPNOTSUPP;
    if (description->flock == operation)
        return 0;
    /* A conversion releases the old lock before it waits for the new one. */
    description->flock = 0;
    if (operation == FLOCK_UNLOCK)
        return 0;
    if (!fd_linux_flock_ready(table, fd, operation))
        return nonblocking ? -LINUX_EAGAIN : SOLIN_FD_BLOCKED;
    description->flock = operation;
    return 0;
}

struct pty *fd_pty_end(const struct fd_table *table, int fd, bool master)
{
    const struct fd_description *description = lookup(table, fd);
    return description && description->kind == (master ? PTY_MASTER : PTY_SLAVE) ?
           description->pty : NULL;
}

long fd_pty(struct fd_table *table, int out[2], unsigned rows, unsigned columns)
{
    int master = find_fd(table, 0);
    int slave = master < 0 ? -1 : find_fd(table, master + 1);
    struct fd_description *front = find_description(0);
    struct fd_description *back = front ? find_description(front - descriptions + 1) : NULL;
    if (slave < 0 || !back)
        return SOLIN_FD_TABLE_FULL;

    struct pty *terminal = pty_create(rows, columns);
    if (!terminal)
        return SOLIN_FD_TABLE_FULL;
    pty_open_slave(terminal);
    *front = (struct fd_description){.kind = PTY_MASTER, .refs = 1, .flags = SOLIN_FD_RDWR | FD_NONBLOCK,
                                     .pty = terminal};
    *back = (struct fd_description){.kind = PTY_SLAVE, .refs = 1, .flags = SOLIN_FD_RDWR,
                                    .pty = terminal};
    table->entries[master] = front;
    table->entries[slave] = back;
    out[0] = master;
    out[1] = slave;
    return 0;
}

long fd_open_pty_master(struct fd_table *table, unsigned flags)
{
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;
    struct pty *terminal = pty_create_linux();
    if (!terminal)
        return FD_PTY_FULL;
    pty_set_permissions(terminal, UINT32_MAX, process_user_id(true), UINT32_MAX);
    *description = (struct fd_description){.kind = PTY_MASTER, .refs = 1, .flags = flags,
                                           .pty = terminal};
    table->entries[fd] = description;
    return fd;
}

long fd_open_pty_slave(struct fd_table *table, struct pty *terminal, unsigned flags)
{
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;
    if (!pty_master_open(terminal) || pty_locked(terminal))
        return FD_PTY_IO_ERROR;
    pty_open_slave(terminal);
    *description = (struct fd_description){.kind = PTY_SLAVE, .refs = 1, .flags = flags,
                                           .pty = terminal};
    table->entries[fd] = description;
    return fd;
}

void fd_init_stdio(struct fd_table *table, bool console_input)
{
    *table = (struct fd_table){0};
    if (console_input)
        table->entries[0] = &console_in;
    table->entries[1] = &console_out;
    table->entries[2] = &console_out;
}

bool fd_inherit(struct fd_table *dest, const struct fd_table *source, const int stdio[3])
{
    struct fd_description *selected[3];
    for (int i = 0; i < 3; ++i) {
        selected[i] = lookup(source, stdio[i]);
        if (!selected[i] && stdio[i] != -1 && stdio[i] != i)
            return false;
    }
    for (int i = 0; i < 3; ++i) {
        dest->entries[i] = selected[i];
        if (selected[i] && !is_console(selected[i]))
            ++selected[i]->refs;
    }
    return true;
}

void fd_clone(struct fd_table *dest, const struct fd_table *source)
{
    *dest = *source;
    for (int i = 0; i < SOLIN_FD_MAX; ++i)
        if (dest->entries[i] && !is_console(dest->entries[i]))
            ++dest->entries[i]->refs;
}

static void local_drop_rights(struct pipe *pipe);
static void local_socket_close(struct fd_description *description);

static void drop_description(struct fd_description *description)
{
    if (is_console(description) || --description->refs)
        return;
    /* A watch survives a close while another fd refers to the same description. */
    for (unsigned i = 0; i < SOLIN_ADDRESS_SPACE_MAX; ++i) {
        if (!epolls[i].used)
            continue;
        for (unsigned j = 0; j < SOLIN_FD_MAX; ++j)
            if (epolls[i].watches[j].target == description)
                epolls[i].watches[j] = (struct epoll_watch){0};
    }
    switch (description->kind) {
    case REGULAR:
    case DIRECTORY: store_stream_drop(description->file.slot); break;
    case PIPE_IN: description->pipe->reader = false; break;
    case PIPE_OUT: description->pipe->writer = false; break;
    case LOCAL_SOCKET:
        local_socket_close(description);
        break;
    case PTY_MASTER:
    case PTY_SLAVE: pty_close(description->pty, description->kind == PTY_MASTER); break;
    case UDP_SOCKET: udp_close(description->udp); break;
    case TCP_SOCKET: tcp_close(description->tcp); break;
    case EPOLL: description->epoll->used = false; break;
    default: break;
    }
}

long fd_close(struct fd_table *table, int fd)
{
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    /* POSIX locks belong to the process and close releases even locks placed via another fd. */
    if (description->kind == REGULAR)
        release_record_locks(table, description->file.slot);
    table->entries[fd] = NULL;
    table->close_on_exec[fd] = false;
    drop_description(description);
    return 0;
}

void fd_close_on_exec(struct fd_table *table)
{
    for (int i = 0; i < SOLIN_FD_MAX; ++i)
        if (table->close_on_exec[i])
            fd_close(table, i);
}

void fd_close_all(struct fd_table *table)
{
    for (int i = 0; i < SOLIN_FD_MAX; ++i)
        if (table->entries[i])
            fd_close(table, i);
}

long fd_open_file_mode(struct fd_table *table, const struct path *path, unsigned flags,
                       unsigned mode, uint32_t uid, uint32_t gid)
{
    if (store_directory(path->slot))
        return SOLIN_FILE_IS_DIRECTORY;
    if (store_socket(path->slot))
        return SOLIN_FILE_INVALID;
    if (path->slot == NO_SLOT && !(flags & SOLIN_FD_CREAT))
        return SOLIN_FILE_MISSING;

    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;
    if (path->slot == NO_SLOT && store_full())
        return SOLIN_FILE_FULL;

    unsigned slot = path->slot;
    if (slot == NO_SLOT || (flags & SOLIN_FD_TRUNC)) {
        if (!(mode == STORE_DEFAULT_MODE ? store_write_file(path, "", 0, false, wall_seconds()) :
              store_open_file(path, mode, wall_seconds(), uid, gid)))
            return file_mutation_error();
        if (slot == NO_SLOT) {
            struct path created;
            if (store_lookup_at(path->parent, path->name, false, &created) || created.slot == NO_SLOT)
                return SOLIN_FILE_IO;
            slot = created.slot;
        }
    }
    if (!store_stream_hold(slot))
        return SOLIN_FILE_IO;
    *description = (struct fd_description){.kind = REGULAR, .refs = 1, .flags = flags,
        .file = {.slot = slot, .metadata = store_metadata(slot), .executable = store_executable(slot)}};
    table->entries[fd] = description;
    return fd;
}

long fd_open_file(struct fd_table *table, const struct path *path, unsigned flags)
{
    return fd_open_file_mode(table, path, flags, STORE_DEFAULT_MODE, 0, 0);
}

long fd_open_directory(struct fd_table *table, unsigned slot, unsigned flags)
{
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;
    if (!store_directory_hold(slot))
        return SOLIN_FILE_NOT_DIRECTORY;
    *description = (struct fd_description){.kind = DIRECTORY, .refs = 1, .flags = flags,
        .file = {.slot = slot, .metadata = store_metadata(slot)}};
    table->entries[fd] = description;
    return fd;
}

static bool character_device(const struct fd_description *description)
{
    return description->kind == PROC_FILE &&
           (description->proc.node == DEVFS_NULL || description->proc.node == DEVFS_URANDOM);
}

long fd_open_proc(struct fd_table *table, uint64_t node, bool directory, unsigned flags)
{
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;
    *description = (struct fd_description){.kind = directory ? PROC_DIRECTORY : PROC_FILE,
        .refs = 1, .flags = flags, .proc = {.node = node}};
    table->entries[fd] = description;
    return fd;
}

static long duplicate_description(struct fd_table *table, struct fd_description *description, int dest)
{
    if (!is_console(description))
        ++description->refs;
    table->entries[dest] = description;
    return dest;
}

long fd_dup(struct fd_table *table, int fd, int start)
{
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    if (start < 0 || start >= SOLIN_FD_MAX)
        return SOLIN_FILE_INVALID;
    int dest = find_fd(table, start);
    return dest < 0 ? SOLIN_FD_TABLE_FULL : duplicate_description(table, description, dest);
}

long fd_dup_to(struct fd_table *table, int fd, int dest)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || dest < 0 || dest >= SOLIN_FD_MAX)
        return SOLIN_FD_BAD_FD;
    if (fd == dest)
        return dest;
    fd_close(table, dest);
    return duplicate_description(table, description, dest);
}

long fd_get_info(const struct fd_table *table, int fd, struct fd_info *info)
{
    const struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    *info = (struct fd_info){.slot = NO_SLOT};
    switch (description->kind) {
    case REGULAR:
        info->type = FD_FILE;
        info->size = store_stream_size(description->file.slot);
        info->executable = description->file.executable;
        break;
    case DIRECTORY: info->type = FD_DIRECTORY; break;
    case CONSOLE_IN:
    case CONSOLE_OUT: info->type = FD_TERMINAL; break;
    case PTY_MASTER:
    case PTY_SLAVE:
        info->type = FD_TERMINAL;
        if (pty_is_linux(description->pty))
            info->proc_node = description->kind == PTY_MASTER ? DEVFS_PTMX :
                              procfs_pts_node(description->pty);
        break;
    case PIPE_IN:
    case PIPE_OUT: info->type = FD_PIPE; break;
    case UDP_SOCKET:
    case LOCAL_SOCKET:
    case TCP_SOCKET: info->type = FD_SOCKET; break;
    case SERVICE_LOG: info->type = FD_LOG; break;
    case EPOLL:
    case EVENTFD: info->type = FD_ANONYMOUS; break;
    case PROC_FILE:
    case PROC_DIRECTORY:
        info->type = description->kind == PROC_FILE ? FD_PROC_FILE : FD_PROC_DIRECTORY;
        info->proc_node = description->proc.node;
        break;
    }
    if (info->type == FD_FILE || info->type == FD_DIRECTORY) {
        info->slot = description->file.slot;
        bool unlinked = info->slot < FILE_COUNT && !store_files()[info->slot].name[0];
        struct store_metadata metadata = unlinked ? description->file.metadata :
            store_metadata(info->slot);
        info->modified = metadata.modified;
        info->nanoseconds = metadata.nanoseconds;
        info->uid = metadata.uid;
        info->gid = metadata.gid;
        info->mode = metadata.mode;
        if (!unlinked && info->type == FD_FILE)
            info->executable = store_executable(info->slot);
    }
    return 0;
}

long fd_get_flags(const struct fd_table *table, int fd)
{
    struct fd_description *description = lookup(table, fd);
    return description ? (long)description->flags : SOLIN_FD_BAD_FD;
}

long fd_set_flags(struct fd_table *table, int fd, unsigned flags)
{
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    const unsigned mutable_flags = SOLIN_FD_APPEND | FD_NONBLOCK;
    description->flags = (description->flags & ~mutable_flags) | (flags & mutable_flags);
    return 0;
}

static bool append_record_lock(unsigned *count, struct record_lock lock)
{
    if (*count == RECORD_LOCK_COUNT)
        return false;
    updated_locks[(*count)++] = lock;
    return true;
}

static long replace_record_locks(struct record_lock wanted)
{
    /* Same-type ranges can be coalesced without increasing the lock count. */
    if (wanted.type != FD_LOCK_UNLOCK) {
        for (unsigned i = 0; i < record_lock_count; ++i) {
            const struct record_lock *lock = &record_locks[i];
            if (lock->owner != wanted.owner || lock->slot != wanted.slot ||
                lock->type != wanted.type || lock->end < wanted.start || lock->start > wanted.end)
                continue;
            if (lock->start < wanted.start)
                wanted.start = lock->start;
            if (lock->end > wanted.end)
                wanted.end = lock->end;
        }
    }
    unsigned count = 0;
    for (unsigned i = 0; i < record_lock_count; ++i) {
        struct record_lock lock = record_locks[i];
        if (lock.owner != wanted.owner || lock.slot != wanted.slot ||
            lock.end <= wanted.start || lock.start >= wanted.end) {
            if (!append_record_lock(&count, lock))
                return FD_LOCK_FULL;
            continue;
        }
        if (lock.start < wanted.start) {
            struct record_lock left = lock;
            left.end = wanted.start;
            if (!append_record_lock(&count, left))
                return FD_LOCK_FULL;
        }
        if (lock.end > wanted.end) {
            lock.start = wanted.end;
            if (!append_record_lock(&count, lock))
                return FD_LOCK_FULL;
        }
    }
    if (wanted.type != FD_LOCK_UNLOCK && !append_record_lock(&count, wanted))
        return FD_LOCK_FULL;
    memcpy(record_locks, updated_locks, count * sizeof(*record_locks));
    record_lock_count = count;
    return 0;
}

long fd_record_lock(const struct fd_table *table, int fd, struct fd_lock_range *range, bool query)
{
    const struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    if (description->kind != REGULAR || range->type > FD_LOCK_UNLOCK ||
        (query && range->type == FD_LOCK_UNLOCK))
        return SOLIN_FILE_INVALID;
    if (!query && ((range->type == FD_LOCK_READ && (description->flags & SOLIN_FD_WRONLY)) ||
        (range->type == FD_LOCK_WRITE && !(description->flags & (SOLIN_FD_WRONLY | SOLIN_FD_RDWR)))))
        return SOLIN_FD_BAD_FD;

    unsigned slot = description->file.slot;
    uint64_t base;
    switch (range->whence) {
    case 0: base = 0; break;
    case 1: base = description->file.offset; break;
    case 2: base = store_stream_size(slot); break;
    default: return SOLIN_FILE_INVALID;
    }
    uint64_t start = base + (uint64_t)range->start;
    if (start >= lock_limit)
        return range->start < 0 ? SOLIN_FILE_INVALID : FD_LOCK_OVERFLOW;
    uint64_t end = lock_limit;
    if (range->length < 0) {
        end = start;
        start += (uint64_t)range->length;
        if (start >= lock_limit)
            return SOLIN_FILE_INVALID;
    } else if (range->length > 0) {
        end = start + (uint64_t)range->length;
        if (end > lock_limit)
            return FD_LOCK_OVERFLOW;
    }

    if (range->type != FD_LOCK_UNLOCK) {
        for (unsigned i = 0; i < record_lock_count; ++i) {
            const struct record_lock *lock = &record_locks[i];
            if (lock->owner == table || lock->slot != slot || lock->end <= start ||
                lock->start >= end || (range->type == FD_LOCK_READ && lock->type == FD_LOCK_READ))
                continue;
            if (!query)
                return FD_LOCK_CONFLICT;
            *range = (struct fd_lock_range){.type = lock->type, .pid = lock->pid,
                .start = lock->start, .length = lock->end == lock_limit ? 0 : lock->end - lock->start};
            return 0;
        }
    }
    if (query) {
        range->type = FD_LOCK_UNLOCK;
        return 0;
    }
    struct record_lock wanted = {.owner = table, .slot = slot, .type = range->type,
        .start = start, .end = end, .pid = process_current_pid()};
    return replace_record_locks(wanted);
}

long fd_seek(struct fd_table *table, int fd, int64_t offset, unsigned whence)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || (description->flags & FD_PATH_ONLY))
        return SOLIN_FD_BAD_FD;
    if (character_device(description))
        return whence <= 2 ? 0 : SOLIN_FILE_INVALID;
    bool proc = description->kind == PROC_FILE || description->kind == PROC_DIRECTORY;
    if (!proc && description->kind != REGULAR && description->kind != DIRECTORY)
        return FD_NOT_SEEKABLE;
    uint64_t position;
    switch (whence) {
    case 0: position = 0; break;
    case 1: position = proc ? description->proc.offset : description->file.offset; break;
    case 2:
        if (proc)
            return SOLIN_FILE_INVALID;
        position = description->kind == DIRECTORY ?
            FILE_COUNT + 2u + (description->file.slot == ROOT_SLOT ? 2 : 0) :
            store_stream_size(description->file.slot);
        break;
    default: return SOLIN_FILE_INVALID;
    }
    uint64_t next = position + (uint64_t)offset;
    if (next > UINT64_MAX >> 1)
        return SOLIN_FILE_INVALID;
    if (proc)
        description->proc.offset = next;
    else
        description->file.offset = next;
    return next;
}

long fd_pipe(struct fd_table *table, int out[2])
{
    int reader = find_fd(table, 0);
    int writer = reader < 0 ? -1 : find_fd(table, reader + 1);
    struct fd_description *input = find_description(0);
    struct fd_description *output = input ? find_description(input - descriptions + 1) : NULL;
    if (writer < 0 || !output)
        return SOLIN_FD_TABLE_FULL;

    for (unsigned i = 0; i < PIPE_COUNT; ++i) {
        struct pipe *pipe = &pipes[i];
        if (pipe->reader || pipe->writer)
            continue;
        pipe->reader = pipe->writer = true;
        pipe->head = pipe->length = 0;
        *input = (struct fd_description){.kind = PIPE_IN, .refs = 1, .pipe = pipe};
        *output = (struct fd_description){.kind = PIPE_OUT, .refs = 1, .flags = SOLIN_FD_WRONLY,
            .pipe = pipe};
        table->entries[reader] = input;
        table->entries[writer] = output;
        out[0] = reader;
        out[1] = writer;
        return 0;
    }
    return SOLIN_FD_TABLE_FULL;
}

long fd_service_log_open(struct fd_table *table, unsigned index)
{
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;
    *description = (struct fd_description){.kind = SERVICE_LOG, .refs = 1, .flags = SOLIN_FD_WRONLY,
        .log = &service_logs[index]};
    table->entries[fd] = description;
    return fd;
}

void fd_service_log_clear(unsigned index)
{
    service_logs[index].head = service_logs[index].length = 0;
}

size_t fd_service_log_read(unsigned index, char *buffer)
{
    const struct service_log *log = &service_logs[index];
    unsigned first = SOLIN_SERVICE_LOG_MAX - log->head;
    if (first > log->length)
        first = log->length;
    memcpy(buffer, log->data + log->head, first);
    memcpy(buffer + first, log->data, log->length - first);
    return log->length;
}

static void service_log_write(struct service_log *log, const char *buffer, size_t count)
{
    if (count >= SOLIN_SERVICE_LOG_MAX) {
        memcpy(log->data, buffer + count - SOLIN_SERVICE_LOG_MAX, SOLIN_SERVICE_LOG_MAX);
        log->head = 0;
        log->length = SOLIN_SERVICE_LOG_MAX;
        return;
    }

    unsigned tail = (log->head + log->length) % SOLIN_SERVICE_LOG_MAX;
    unsigned first = SOLIN_SERVICE_LOG_MAX - tail;
    if (first > count)
        first = count;
    memcpy(log->data + tail, buffer, first);
    memcpy(log->data, buffer + first, count - first);
    log->length += count;
    if (log->length > SOLIN_SERVICE_LOG_MAX) {
        log->head = (log->head + log->length - SOLIN_SERVICE_LOG_MAX) % SOLIN_SERVICE_LOG_MAX;
        log->length = SOLIN_SERVICE_LOG_MAX;
    }
}

static long pipe_read(struct pipe *pipe, void *buffer, size_t count, bool peek)
{
    if (!pipe->length)
        return pipe->writer ? SOLIN_FD_BLOCKED : 0;
    if (count > pipe->length)
        count = pipe->length;
    unsigned first = PIPE_BYTES - pipe->head;
    if (first > count)
        first = count;
    memcpy(buffer, pipe->data + pipe->head, first);
    memcpy((char *)buffer + first, pipe->data, count - first);
    if (!peek) {
        pipe->head = (pipe->head + count) % PIPE_BYTES;
        pipe->length -= count;
    }
    return count;
}

static long pipe_write(struct pipe *pipe, const void *buffer, size_t count)
{
    if (!pipe->reader)
        return SOLIN_FD_BROKEN_PIPE;
    unsigned available = PIPE_BYTES - pipe->length;
    if (!available)
        return SOLIN_FD_BLOCKED;
    if (count > available)
        count = available;
    unsigned tail = (pipe->head + pipe->length) % PIPE_BYTES;
    unsigned first = PIPE_BYTES - tail;
    if (first > count)
        first = count;
    memcpy(pipe->data + tail, buffer, first);
    memcpy(pipe->data, (const char *)buffer + first, count - first);
    pipe->length += count;
    return count;
}

#include "local_rights.h"

long fd_read(struct fd_table *table, int fd, void *buffer, size_t count, bool console_input)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || description->kind == CONSOLE_OUT || description->kind == PIPE_OUT ||
        (description->kind == UDP_SOCKET && !(description->flags & SOLIN_FD_RDWR)) ||
        description->kind == SERVICE_LOG ||
        ((description->kind == REGULAR || character_device(description)) && (description->flags & SOLIN_FD_WRONLY)))
        return SOLIN_FD_BAD_FD;
    if (description->kind == DIRECTORY || description->kind == PROC_DIRECTORY)
        return SOLIN_FILE_IS_DIRECTORY;
    if (description->kind == EPOLL)
        return SOLIN_FILE_INVALID;
    if (description->kind == EVENTFD) {
        if (count < sizeof(uint64_t))
            return SOLIN_FILE_INVALID;
        if (!description->event.count)
            return SOLIN_FD_BLOCKED;
        uint64_t value = description->event.semaphore ? 1 : description->event.count;
        description->event.count -= value;
        memcpy(buffer, &value, sizeof(value));
        return sizeof(value);
    }
    if (!count)
        return 0;
    if (description->kind == CONSOLE_IN) {
        if (!console_input || !console_read_ready(count))
            return SOLIN_FD_BLOCKED;
        return console_read_input(buffer, count);
    }
    if (description->kind == PIPE_IN)
        return pipe_read(description->pipe, buffer, count, false);
    if (description->kind == LOCAL_SOCKET)
        return description->local.input ?
               local_read(description->local.input, buffer, count, false, NULL, NULL) :
               FD_NOT_CONNECTED;
    if (is_pty(description)) {
        bool master = description->kind == PTY_MASTER;
        if (!master && !pty_is_linux(description->pty) && !console_input && pty_session(description->pty) &&
            pty_master_open(description->pty))
            return SOLIN_FD_BLOCKED;
        return pty_read_end(description->pty, master, buffer, count);
    }
    if (description->kind == TCP_SOCKET)
        return tcp_read(description->tcp, buffer, count, false);
    if (description->kind == UDP_SOCKET) {
        long result = udp_read(description->udp, buffer, count, NULL, false);
        return result == SOLIN_NET_NOT_BOUND ? SOLIN_FD_BLOCKED : result;
    }
    uint64_t *offset = description->kind == PROC_FILE ? &description->proc.offset : &description->file.offset;
    long bytes = fd_pread(table, fd, buffer, count, *offset);
    if (bytes > 0)
        *offset += bytes;
    return bytes;
}

long fd_file_pread(struct fd_table *table, int fd, void *buffer, size_t count, uint64_t offset)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || (description->flags & (SOLIN_FD_WRONLY | FD_PATH_ONLY)))
        return SOLIN_FD_BAD_FD;
    if (description->kind == DIRECTORY || description->kind == PROC_DIRECTORY)
        return SOLIN_FILE_IS_DIRECTORY;
    if (description->kind != REGULAR)
        return FD_NOT_SEEKABLE;
    if (offset >= FILE_MAX)
        return 0;
    if (count > FILE_MAX)
        count = FILE_MAX;
    int bytes = store_stream_read(description->file.slot, buffer, offset, count);
    return bytes < 0 ? SOLIN_FILE_IO : bytes;
}

long fd_pread(struct fd_table *table, int fd, void *buffer, size_t count, uint64_t offset)
{
    const struct fd_description *description = lookup(table, fd);
    if (description && character_device(description)) {
        if (description->flags & SOLIN_FD_WRONLY)
            return SOLIN_FD_BAD_FD;
        return description->proc.node == DEVFS_NULL ? 0 : rng_read(buffer, count, false);
    }
    if (description && description->kind == PROC_FILE)
        return count ? procfs_read(description->proc.node, buffer, count, offset) : 0;
    return fd_file_pread(table, fd, buffer, count, offset);
}

static struct fd_description *writable_description(const struct fd_table *table, int fd)
{
    struct fd_description *description = lookup(table, fd);
    if (description && description->kind == EPOLL)
        return NULL;
    if (!description || description->kind == CONSOLE_IN || description->kind == PIPE_IN ||
        (description->kind == UDP_SOCKET && !(description->flags & SOLIN_FD_RDWR)) ||
        description->kind == DIRECTORY ||
        (description->kind == PROC_FILE && !character_device(description)) || description->kind == PROC_DIRECTORY ||
        ((description->kind == REGULAR || character_device(description)) &&
         !(description->flags & (SOLIN_FD_WRONLY | SOLIN_FD_RDWR))))
        return NULL;
    return description;
}

bool fd_is_tcp_stream(const struct fd_table *table, int fd)
{
    const struct fd_description *description = lookup(table, fd);
    return description && description->kind == TCP_SOCKET;
}

bool fd_can_write(const struct fd_table *table, int fd)
{
    return writable_description(table, fd) != NULL;
}

static long write_regular(unsigned slot, const void *buffer, size_t count, uint64_t offset)
{
    if (!count)
        return 0;
    if (offset >= FILE_MAX)
        return SOLIN_FILE_FULL;
    if (count > FILE_MAX - offset)
        count = FILE_MAX - offset;
    if (store_service_data_frozen(slot))
        return SOLIN_FILE_BUSY;
    if (!store_stream_write(slot, buffer, offset, count, wall_seconds()))
        return file_mutation_error();
    return count;
}

long fd_pwrite(struct fd_table *table, int fd, const void *buffer, size_t count, uint64_t offset)
{
    const struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    if (character_device(description))
        return writable_description(table, fd) ? (long)count : SOLIN_FD_BAD_FD;
    if (description->kind != REGULAR)
        return FD_NOT_SEEKABLE;
    if (!writable_description(table, fd))
        return SOLIN_FD_BAD_FD;
    unsigned slot = description->file.slot;
    /* Linux applies O_APPEND to pwrite without moving the open description's offset. */
    if (description->flags & SOLIN_FD_APPEND)
        offset = store_stream_size(slot);
    return write_regular(slot, buffer, count, offset);
}

long fd_truncate(struct fd_table *table, int fd, uint64_t size)
{
    const struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    if (description->kind != REGULAR || !writable_description(table, fd))
        return SOLIN_FILE_INVALID;
    if (size > FILE_MAX)
        return SOLIN_FILE_FULL;
    if (store_service_data_frozen(description->file.slot))
        return SOLIN_FILE_BUSY;
    return store_stream_truncate(description->file.slot, size, wall_seconds()) ? 0 : file_mutation_error();
}

long fd_sync(const struct fd_table *table, int fd)
{
    const struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    if (description->kind != REGULAR && description->kind != DIRECTORY)
        return SOLIN_FILE_INVALID;
    return store_sync() ? 0 : SOLIN_FILE_IO;
}

long fd_write(struct fd_table *table, int fd, const void *buffer, size_t count)
{
    struct fd_description *description = writable_description(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    if (description->kind == EVENTFD) {
        uint64_t value;
        if (count < sizeof(value))
            return SOLIN_FILE_INVALID;
        memcpy(&value, buffer, sizeof(value));
        if (value == UINT64_MAX)
            return SOLIN_FILE_INVALID;
        if (value > UINT64_MAX - 1 - description->event.count)
            return SOLIN_FD_BLOCKED;
        description->event.count += value;
        return sizeof(value);
    }
    if (character_device(description))
        return count;
    if (!count)
        return 0;
    if (description->kind == CONSOLE_OUT) {
        for (size_t i = 0; i < count; ++i)
            console_terminal_putc(((const char *)buffer)[i]);
        return count;
    }
    if (description->kind == PIPE_OUT)
        return pipe_write(description->pipe, buffer, count);
    if (description->kind == LOCAL_SOCKET)
        return description->local.output ? pipe_write(description->local.output, buffer, count) :
                                           FD_NOT_CONNECTED;
    if (is_pty(description))
        return pty_write_end(description->pty, description->kind == PTY_MASTER, buffer, count);
    if (description->kind == TCP_SOCKET)
        return tcp_write(description->tcp, buffer, count);
    if (description->kind == UDP_SOCKET)
        return udp_send_buffered(description->udp, buffer, count, NULL);
    if (description->kind == SERVICE_LOG) {
        service_log_write(description->log, buffer, count);
        return count;
    }

    unsigned slot = description->file.slot;
    uint64_t offset = (description->flags & SOLIN_FD_APPEND) ?
        store_stream_size(slot) : description->file.offset;
    long written = write_regular(slot, buffer, count, offset);
    if (written > 0)
        description->file.offset = offset + written;
    return written;
}

bool fd_ready(struct fd_table *table, int fd, bool writing, bool console_input)
{
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return true;
    if (writing && description->kind == PIPE_OUT)
        return !description->pipe->reader || description->pipe->length < PIPE_BYTES;
    if (!writing && description->kind == PIPE_IN)
        return !description->pipe->writer || description->pipe->length;
    if (description->kind == LOCAL_SOCKET) {
        const struct pipe *pipe = writing ? description->local.output : description->local.input;
        if (!pipe)
            return writing || !description->local.backlog || description->local.waiting;
        return writing ? !pipe->reader || pipe->length < PIPE_BYTES : !pipe->writer || pipe->length;
    }
    if (!writing && description->kind == CONSOLE_IN)
        return console_input && console_input_ready();
    if (is_pty(description)) {
        bool master = description->kind == PTY_MASTER;
        bool readable = console_input || pty_is_linux(description->pty) || !pty_session(description->pty);
        unsigned events = pty_poll(description->pty, master, readable);
        unsigned mask = (writing ? LINUX_POLLOUT : LINUX_POLLIN) | LINUX_POLLHUP;
        return (events & mask) || (!writing && !master && readable &&
                                  pty_read_timed_out(description->pty));
    }
    if (description->kind == TCP_SOCKET)
        return tcp_ready(description->tcp, writing);
    if (description->kind == UDP_SOCKET && (description->flags & SOLIN_FD_RDWR))
        return writing ? udp_write_ready(description->udp) : udp_ready(description->udp);
    if (description->kind == EVENTFD)
        return writing ? description->event.count < UINT64_MAX - 1 : description->event.count != 0;
    return true;
}

static unsigned poll_description(const struct fd_description *description, unsigned events,
                                 bool console_input)
{
    unsigned available = LINUX_POLLIN | LINUX_POLLRDNORM | LINUX_POLLOUT | LINUX_POLLWRNORM;
    switch (description->kind) {
    case CONSOLE_IN:
        available = console_input && console_poll_ready() ? LINUX_POLLIN | LINUX_POLLRDNORM : 0;
        break;
    case CONSOLE_OUT:
        available = LINUX_POLLOUT | LINUX_POLLWRNORM;
        break;
    case PTY_MASTER:
    case PTY_SLAVE:
        available = pty_poll(description->pty, description->kind == PTY_MASTER,
                             console_input || pty_is_linux(description->pty) ||
                             !pty_session(description->pty));
        break;
    case PIPE_IN:
        available = description->pipe->length ? LINUX_POLLIN | LINUX_POLLRDNORM : 0;
        if (!description->pipe->writer)
            available |= LINUX_POLLHUP;
        break;
    case PIPE_OUT:
        available = description->pipe->length < PIPE_BYTES ? LINUX_POLLOUT | LINUX_POLLWRNORM : 0;
        if (!description->pipe->reader)
            available |= LINUX_POLLERR;
        break;
    case LOCAL_SOCKET: {
        const struct pipe *input = description->local.input, *output = description->local.output;
        available = 0;
        if (!input) {
            available = description->local.waiting ? LINUX_POLLIN | LINUX_POLLRDNORM : 0;
            if (!description->local.backlog)
                available |= LINUX_POLLHUP | LINUX_POLLOUT | LINUX_POLLWRNORM;
            break;
        }
        if (input->length || !input->writer)
            available |= LINUX_POLLIN | LINUX_POLLRDNORM;
        if (!output->reader || output->length < PIPE_BYTES)
            available |= LINUX_POLLOUT | LINUX_POLLWRNORM;
        if (!input->writer)
            available |= LINUX_POLLRDHUP;
        if (!input->writer && !output->reader)
            available |= LINUX_POLLHUP;
        break;
    }
    case TCP_SOCKET: {
        unsigned state = tcp_events(description->tcp);
        available = 0;
        if (state & TCP_EVENT_READ)
            available |= LINUX_POLLIN | LINUX_POLLRDNORM;
        if (state & TCP_EVENT_WRITE)
            available |= LINUX_POLLOUT | LINUX_POLLWRNORM;
        if (state & TCP_EVENT_ERROR)
            available |= LINUX_POLLERR;
        if (state & TCP_EVENT_HANGUP)
            available |= LINUX_POLLHUP;
        if (state & TCP_EVENT_PEER_FIN)
            available |= LINUX_POLLRDHUP;
        break;
    }
    case UDP_SOCKET:
        available = udp_write_ready(description->udp) ? LINUX_POLLOUT | LINUX_POLLWRNORM : 0;
        if (udp_ready(description->udp))
            available |= LINUX_POLLIN | LINUX_POLLRDNORM;
        break;
    case EPOLL:
        available = 0;
        for (unsigned i = 0; i < SOLIN_FD_MAX; ++i) {
            if (description->epoll->watches[i].pending) {
                available = LINUX_POLLIN | LINUX_POLLRDNORM;
                break;
            }
        }
        break;
    case EVENTFD:
        available = 0;
        if (description->event.count)
            available |= LINUX_POLLIN | LINUX_POLLRDNORM;
        if (description->event.count < UINT64_MAX - 1)
            available |= LINUX_POLLOUT | LINUX_POLLWRNORM;
        break;
    default:
        break;
    }
    return available & (events | LINUX_POLLERR | LINUX_POLLHUP);
}

unsigned fd_linux_poll(struct fd_table *table, int fd, unsigned events, bool console_input)
{
    const struct fd_description *description = lookup(table, fd);
    if (!description)
        return fd < 0 ? 0 : LINUX_POLLNVAL;
    return poll_description(description, events, console_input);
}

enum {
    EPOLL_CTL_ADD = 1, EPOLL_CTL_DEL = 2, EPOLL_CTL_MOD = 3,
    EPOLL_CLOEXEC = 02000000, EPOLLONESHOT = 1u << 30, EPOLLET = 1u << 31,
    EFD_SEMAPHORE = 1, EFD_NONBLOCK = 04000, EFD_CLOEXEC = 02000000,
};

long fd_linux_eventfd(struct fd_table *table, uint32_t initial, unsigned flags)
{
    if (flags & ~(EFD_SEMAPHORE | EFD_NONBLOCK | EFD_CLOEXEC))
        return -LINUX_EINVAL;
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return -LINUX_EMFILE;
    *description = (struct fd_description){
        .kind = EVENTFD, .refs = 1,
        .flags = SOLIN_FD_RDWR | (flags & EFD_NONBLOCK ? FD_NONBLOCK : 0),
        .event = {.count = initial, .semaphore = (flags & EFD_SEMAPHORE) != 0},
    };
    table->entries[fd] = description;
    table->close_on_exec[fd] = (flags & EFD_CLOEXEC) != 0;
    return fd;
}

static void epoll_update_watch(struct epoll_watch *watch)
{
    if (!watch->target || watch->disabled)
        return;
    unsigned events = poll_description(watch->target, watch->event.events, false);
    if (watch->event.events & EPOLLET)
        /* Discard stale readiness and retain undelivered transitions. */
        watch->pending = ((events & ~watch->previous) | watch->pending) & events;
    else
        watch->pending = events;
    watch->previous = events;
}

void fd_linux_epoll_refresh(void)
{
    for (unsigned i = 0; i < SOLIN_ADDRESS_SPACE_MAX; ++i) {
        if (!epolls[i].used)
            continue;
        for (unsigned j = 0; j < SOLIN_FD_MAX; ++j)
            epoll_update_watch(&epolls[i].watches[j]);
    }
}

long fd_linux_epoll_create(struct fd_table *table, unsigned flags)
{
    if (flags & ~EPOLL_CLOEXEC)
        return -LINUX_EINVAL;
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return -LINUX_EMFILE;
    for (unsigned i = 0; i < SOLIN_ADDRESS_SPACE_MAX; ++i) {
        struct epoll *epoll = &epolls[i];
        if (epoll->used)
            continue;
        *epoll = (struct epoll){.used = true};
        *description = (struct fd_description){.kind = EPOLL, .refs = 1, .epoll = epoll};
        table->entries[fd] = description;
        table->close_on_exec[fd] = (flags & EPOLL_CLOEXEC) != 0;
        return fd;
    }
    return -LINUX_ENFILE;
}

long fd_linux_epoll_ctl(struct fd_table *table, int epfd, int operation, int fd, uintptr_t event)
{
    const struct fd_description *description = lookup(table, epfd), *target = lookup(table, fd);
    if (!description || !target)
        return -LINUX_EBADF;
    if (description->kind != EPOLL || epfd == fd)
        return -LINUX_EINVAL;
    if (target->kind != TCP_SOCKET && target->kind != UDP_SOCKET && target->kind != LOCAL_SOCKET &&
        target->kind != PIPE_IN &&
        target->kind != PIPE_OUT && target->kind != EVENTFD)
        return -LINUX_EPERM;
    if (operation != EPOLL_CTL_ADD && operation != EPOLL_CTL_DEL && operation != EPOLL_CTL_MOD)
        return -LINUX_EINVAL;
    struct linux_epoll_event requested = {0};
    if (operation != EPOLL_CTL_DEL) {
        if (!user_range(event, sizeof(requested), false))
            return -LINUX_EFAULT;
        memcpy(&requested, (const void *)event, sizeof(requested));
        unsigned supported = LINUX_POLLIN | LINUX_POLLOUT | LINUX_POLLPRI | LINUX_POLLRDNORM |
                             LINUX_POLLWRNORM | LINUX_POLLRDHUP | LINUX_POLLERR | LINUX_POLLHUP |
                             EPOLLET | EPOLLONESHOT;
        if (requested.events & ~supported)
            return -LINUX_EINVAL;
    }

    struct epoll_watch *free_watch = NULL, *watch = NULL;
    for (unsigned i = 0; i < SOLIN_FD_MAX; ++i) {
        struct epoll_watch *slot = &description->epoll->watches[i];
        if (slot->target == target && slot->fd == (unsigned)fd)
            watch = slot;
        if (!slot->target && !free_watch)
            free_watch = slot;
    }
    if (operation == EPOLL_CTL_ADD) {
        if (watch)
            return -LINUX_EEXIST;
        if (!free_watch)
            return -LINUX_ENOSPC;
        watch = free_watch;
    } else if (!watch) {
        return -LINUX_ENOENT;
    }
    *watch = (struct epoll_watch){0};
    if (operation != EPOLL_CTL_DEL) {
        watch->target = table->entries[fd];
        watch->fd = fd;
        watch->event = requested;
        epoll_update_watch(watch);
    }
    return 0;
}

bool fd_linux_epoll_ready(const struct fd_table *table, int epfd)
{
    const struct fd_description *description = lookup(table, epfd);
    if (!description || description->kind != EPOLL)
        return true;
    for (unsigned i = 0; i < SOLIN_FD_MAX; ++i)
        if (description->epoll->watches[i].pending)
            return true;
    return false;
}

long fd_linux_epoll_collect(struct fd_table *table, int epfd, uintptr_t output, int maximum)
{
    struct fd_description *description = lookup(table, epfd);
    if (!description)
        return -LINUX_EBADF;
    if (description->kind != EPOLL || maximum <= 0 ||
        maximum > INT32_MAX / (int)sizeof(struct linux_epoll_event))
        return -LINUX_EINVAL;
    unsigned capacity = maximum < SOLIN_FD_MAX ? maximum : SOLIN_FD_MAX;
    if (!user_range(output, capacity * sizeof(struct linux_epoll_event), true))
        return -LINUX_EFAULT;

    struct epoll *epoll = description->epoll;
    unsigned count = 0, index = epoll->next;
    for (unsigned i = 0; i < SOLIN_FD_MAX && count < capacity; ++i) {
        struct epoll_watch *watch = &epoll->watches[index];
        index = (index + 1) % SOLIN_FD_MAX;
        if (!watch->pending)
            continue;
        struct linux_epoll_event event = {.events = watch->pending, .data = watch->event.data};
        memcpy((void *)(output + count * sizeof(event)), &event, sizeof(event));
        ++count;
        if (watch->event.events & EPOLLONESHOT)
            watch->disabled = true;
        if (watch->disabled || (watch->event.events & EPOLLET))
            watch->pending = 0;
    }
    epoll->next = index;
    return count;
}

static long native_fd_result(const struct fd_table *table, int fd, long result)
{
    const struct fd_description *description = lookup(table, fd);
    if (result == SOLIN_FD_BLOCKED && description && (description->flags & FD_NONBLOCK))
        return SOLIN_FD_WOULD_BLOCK;
    return result;
}

long fd_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                uintptr_t a2, bool console_input)
{
    if (call == SOLIN_SYS_FD_OPEN) {
        struct path path;
        long result = user_path_follow(a0, false, &path);
        if (result < 0)
            return result;
        if (a1 != SOLIN_FD_RDONLY &&
            (kernel_boot_protected(&path) || store_package_protected(&path)))
            return SOLIN_FILE_BUSY;
        const unsigned access = SOLIN_FD_WRONLY | SOLIN_FD_RDWR;
        const unsigned modes = SOLIN_FD_CREAT | SOLIN_FD_TRUNC | SOLIN_FD_APPEND;
        if ((a1 & ~(unsigned long)(access | modes)) || (a1 & access) == access ||
            ((a1 & (SOLIN_FD_TRUNC | SOLIN_FD_APPEND)) && !(a1 & access)))
            return SOLIN_FILE_INVALID;
        return fd_open_file(table, &path, a1);
    }
    if (call == SOLIN_SYS_FD_PIPE) {
        int pair[2];
        if (!user_range(a0, sizeof(pair), true))
            return SOLIN_FILE_INVALID;
        long result = fd_pipe(table, pair);
        if (!result)
            memcpy((void *)a0, pair, sizeof(pair));
        return result;
    }
    if (a0 >= SOLIN_FD_MAX)
        return SOLIN_FD_BAD_FD;
    switch (call) {
    case SOLIN_SYS_FD_NONBLOCK: {
        struct fd_description *description = lookup(table, a0);
        if (!description)
            return SOLIN_FD_BAD_FD;
        if (a1 > 1)
            return SOLIN_FILE_INVALID;
        return fd_set_flags(table, a0,
            (description->flags & ~FD_NONBLOCK) | (a1 ? FD_NONBLOCK : 0));
    }
    case SOLIN_SYS_FD_READ:
        if (user_range(a1, a2, true))
            return native_fd_result(table, a0, fd_read(table, a0, (void *)a1, a2, console_input));
        return SOLIN_FILE_INVALID;
    case SOLIN_SYS_FD_WRITE:
        if (user_range(a1, a2, false))
            return native_fd_result(table, a0, fd_write(table, a0, (const void *)a1, a2));
        return SOLIN_FILE_INVALID;
    case SOLIN_SYS_FD_CLOSE:
        return fd_close(table, a0);
    case SOLIN_SYS_FD_SIZE: {
        const struct fd_description *description = lookup(table, a0);
        if (!description || description->kind != REGULAR)
            return SOLIN_FD_BAD_FD;
        return store_stream_size(description->file.slot);
    }
    case SOLIN_SYS_FD_ISATTY: {
        struct fd_description *description = lookup(table, a0);
        return description ? is_console(description) || is_pty(description) : SOLIN_FD_BAD_FD;
    }
    default:
        return SOLIN_FILE_INVALID;
    }
}

static long socket_open(struct fd_table *table, uintptr_t domain, uintptr_t type, uintptr_t protocol)
{
    bool dhcp = protocol == SOLIN_IPPROTO_DHCP;
    bool datagram = type == SOLIN_SOCK_DGRAM && (!protocol || protocol == SOLIN_IPPROTO_UDP || dhcp);
    bool stream = type == SOLIN_SOCK_STREAM && (!protocol || protocol == SOLIN_IPPROTO_TCP);
    if (domain != SOLIN_AF_INET || (!datagram && !stream))
        return SOLIN_NET_INVALID;
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;
    if (datagram) {
        struct udp_socket *socket = udp_open(dhcp);
        if (!socket)
            return SOLIN_NET_NO_BUFFERS;
        *description = (struct fd_description){.kind = UDP_SOCKET, .refs = 1, .udp = socket};
    } else {
        struct tcp_socket *socket = tcp_open();
        if (!socket)
            return SOLIN_NET_NO_BUFFERS;
        *description = (struct fd_description){.kind = TCP_SOCKET, .refs = 1, .tcp = socket};
    }
    table->entries[fd] = description;
    return fd;
}

static long socket_send(struct udp_socket *socket, uintptr_t address, uintptr_t buffer,
                        size_t count, uint64_t *deadline)
{
    struct solin_sockaddr_in peer;
    long result;
    if (count > SOLIN_UDP_MAX_PAYLOAD) {
        result = SOLIN_NET_TOO_BIG;
    } else if (!user_range(address, sizeof(peer), false) || !user_range(buffer, count, false)) {
        result = SOLIN_NET_INVALID;
    } else {
        memcpy(&peer, (const void *)address, sizeof(peer));
        result = udp_send(socket, (const void *)buffer, count, &peer);
    }

    if (result == SOLIN_NET_AGAIN) {
        uint64_t now = timer_ticks();
        if (!*deadline)
            *deadline = now + timer_frequency();
        if (now < *deadline)
            return SOLIN_FD_BLOCKED;
        result = SOLIN_NET_TIMED_OUT;
    }
    *deadline = 0;
    return result;
}

static long socket_accept(struct fd_table *table, struct tcp_socket *listener,
                          struct solin_sockaddr_in *peer)
{
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;

    struct tcp_socket *accepted;
    long result = tcp_accept(listener, &accepted, peer);
    if (result < 0)
        return result;
    *description = (struct fd_description){.kind = TCP_SOCKET, .refs = 1, .tcp = accepted};
    table->entries[fd] = description;
    return fd;
}

long fd_socket_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                       uintptr_t a2, uintptr_t a3, uint64_t *send_deadline)
{
    if (call == SOLIN_SYS_SOCKET)
        return socket_open(table, a0, a1, a2);

    struct fd_description *description = a0 < SOLIN_FD_MAX ? lookup(table, a0) : NULL;
    if (call == SOLIN_SYS_SENDTO && (!description || description->kind != UDP_SOCKET))
        *send_deadline = 0;
    if (!description || (description->kind != UDP_SOCKET && description->kind != TCP_SOCKET))
        return description ? SOLIN_NET_NOT_SOCKET : SOLIN_FD_BAD_FD;

    struct solin_sockaddr_in peer;
    switch (call) {
    case SOLIN_SYS_BIND:
        if (!user_range(a1, sizeof(peer), false))
            return SOLIN_NET_INVALID;
        memcpy(&peer, (const void *)a1, sizeof(peer));
        if (description->kind == TCP_SOCKET)
            return tcp_bind(description->tcp, &peer);
        return udp_bind(description->udp, &peer);
    case SOLIN_SYS_SENDTO:
        if (description->kind != UDP_SOCKET)
            return SOLIN_NET_INVALID;
        return socket_send(description->udp, a3, a1, a2, send_deadline);
    case SOLIN_SYS_RECVFROM: {
        if (description->kind != UDP_SOCKET)
            return SOLIN_NET_INVALID;
        /* Any datagram can fill at most this much of a larger user buffer. */
        size_t count = a2 < SOLIN_UDP_MAX_PAYLOAD ? a2 : SOLIN_UDP_MAX_PAYLOAD;
        if (!user_range(a1, count, true) || (a3 && !user_range(a3, sizeof(peer), true)))
            return SOLIN_NET_INVALID;
        long result = udp_read(description->udp, (void *)a1, count, &peer, false);
        if (result >= 0 && a3)
            memcpy((void *)a3, &peer, sizeof(peer));
        return result;
    }
    case SOLIN_SYS_LISTEN:
        if (description->kind != TCP_SOCKET || a1 > 0x7fffffffu)
            return SOLIN_NET_INVALID;
        return tcp_listen(description->tcp, a1);
    case SOLIN_SYS_ACCEPT: {
        if (description->kind != TCP_SOCKET || (a1 && !user_range(a1, sizeof(peer), true)))
            return SOLIN_NET_INVALID;
        long result = socket_accept(table, description->tcp, &peer);
        if (result >= 0 && a1)
            memcpy((void *)a1, &peer, sizeof(peer));
        return native_fd_result(table, a0, result);
    }
    case SOLIN_SYS_CONNECT:
        if (description->kind != TCP_SOCKET || !user_range(a1, sizeof(peer), false))
            return SOLIN_NET_INVALID;
        memcpy(&peer, (const void *)a1, sizeof(peer));
        return tcp_connect(description->tcp, &peer);
    default:
        return SOLIN_NET_INVALID;
    }
}

long fd_linux_socket_result(long result, bool nonblocking)
{
    switch (result) {
    case SOLIN_FD_BLOCKED: return nonblocking ? -LINUX_EAGAIN : result;
    case SOLIN_FD_BAD_FD: return -LINUX_EBADF;
    case SOLIN_FD_TABLE_FULL: return -LINUX_EMFILE;
    case SOLIN_FD_BROKEN_PIPE: return -LINUX_EPIPE;
    case SOLIN_NET_NO_DEVICE: return -LINUX_ENODEV;
    case SOLIN_NET_INVALID:
    case SOLIN_NET_NOT_BOUND: return -LINUX_EINVAL;
    case SOLIN_NET_TIMED_OUT: return -LINUX_ETIMEDOUT;
    case SOLIN_NET_TOO_BIG: return -LINUX_EMSGSIZE;
    case SOLIN_NET_IO: return -LINUX_EIO;
    case SOLIN_NET_UNREACHABLE: return -LINUX_ENETUNREACH;
    case SOLIN_NET_ADDRESS_IN_USE: return -LINUX_EADDRINUSE;
    case SOLIN_NET_NOT_SOCKET: return -LINUX_ENOTSOCK;
    case SOLIN_NET_DOWN: return -LINUX_ENETDOWN;
    case SOLIN_NET_NO_BUFFERS: return -LINUX_ENOBUFS;
    case SOLIN_NET_AGAIN: return -LINUX_EAGAIN;
    case SOLIN_NET_ADDRESS_NOT_AVAILABLE: return -LINUX_EADDRNOTAVAIL;
    case SOLIN_NET_CONNECTION_REFUSED: return -LINUX_ECONNREFUSED;
    case SOLIN_NET_CONNECTION_RESET: return -LINUX_ECONNRESET;
    case SOLIN_NET_NOT_CONNECTED: return -LINUX_ENOTCONN;
    case SOLIN_NET_ALREADY_CONNECTED: return -LINUX_EISCONN;
    default: return result;
    }
}

enum {
    LINUX_AF_UNIX = 1,
    LINUX_SOCK_NONBLOCK = 04000, LINUX_SOCK_CLOEXEC = 02000000,
    LINUX_SOL_SOCKET = 1, LINUX_SO_REUSEADDR = 2, LINUX_SO_TYPE = 3, LINUX_SO_ERROR = 4,
    LINUX_SO_PROTOCOL = 38, LINUX_SO_DOMAIN = 39,
    LINUX_SO_PEERCRED = 17,
    LINUX_TCP_NODELAY = 1,
};

struct linux_sockaddr_in {
    uint16_t family;
    uint8_t port[2], address[4], padding[8];
};
_Static_assert(sizeof(struct linux_sockaddr_in) == 16, "Linux sockaddr_in layout");

static unsigned socket_flags(unsigned type)
{
    return SOLIN_FD_RDWR | (type & LINUX_SOCK_NONBLOCK ? FD_NONBLOCK : 0);
}

static void local_socket_close(struct fd_description *description)
{
    if (description->local.input) {
        description->local.input->reader = false;
        description->local.output->writer = false;
        local_drop_rights(description->local.input);
    }
    if (description->local.slot < FILE_COUNT) {
        bound_sockets[description->local.slot] = NULL;
        store_stream_drop(description->local.slot);
    }
    for (struct fd_description *pending = description->local.first; pending;) {
        struct fd_description *next = pending->local.next;
        drop_description(pending);
        pending = next;
    }
}

static struct fd_description local_description(unsigned type)
{
    return (struct fd_description){
        .kind = LOCAL_SOCKET, .refs = 1, .flags = socket_flags(type),
        .local = {
            .slot = NO_SLOT, .connect_slot = NO_SLOT,
            .name = {.family = LINUX_AF_UNIX},
            .peer_name = {.family = LINUX_AF_UNIX},
        },
    };
}

static struct peer_credentials local_credentials(void)
{
    return (struct peer_credentials){process_current_pid(), process_user_id(true), process_group_id(true)};
}

static bool local_connect_pair(struct fd_description *first, struct fd_description *second)
{
    for (unsigned i = 0; i < LOCAL_SOCKET_PAIR_COUNT; ++i) {
        struct pipe *channels = local_channels[i];
        if (channels[0].reader || channels[0].writer || channels[1].reader || channels[1].writer)
            continue;
        for (unsigned end = 0; end < 2; ++end)
            channels[end] = (struct pipe){.reader = true, .writer = true};
        first->local.input = &channels[0];
        first->local.output = &channels[1];
        second->local.input = &channels[1];
        second->local.output = &channels[0];
        return true;
    }
    return false;
}

static long linux_socket_pair(struct fd_table *table, int domain, unsigned type, int protocol,
                              uintptr_t pointer)
{
    int pair[2];
    if (domain == SOLIN_AF_INET)
        return -LINUX_EOPNOTSUPP;
    if (domain != LINUX_AF_UNIX)
        return -LINUX_EAFNOSUPPORT;
    if ((type & ~(LINUX_SOCK_NONBLOCK | LINUX_SOCK_CLOEXEC)) != SOLIN_SOCK_STREAM)
        return -LINUX_ESOCKTNOSUPPORT;
    if (protocol && protocol != LINUX_AF_UNIX)
        return -LINUX_EPROTONOSUPPORT;
    if (!user_range(pointer, sizeof(pair), true))
        return -LINUX_EFAULT;

    pair[0] = find_fd(table, 0);
    pair[1] = pair[0] < 0 ? -1 : find_fd(table, pair[0] + 1);
    struct fd_description *first = find_description(0);
    struct fd_description *second = first ? find_description(first - descriptions + 1) : NULL;
    if (pair[1] < 0 || !second)
        return -LINUX_EMFILE;

    *first = *second = local_description(type);
    if (!local_connect_pair(first, second)) {
        first->refs = second->refs = 0;
        return -LINUX_ENOBUFS;
    }
    first->local.credentials = second->local.credentials = local_credentials();
    table->entries[pair[0]] = first;
    table->entries[pair[1]] = second;
    table->close_on_exec[pair[0]] = table->close_on_exec[pair[1]] = (type & LINUX_SOCK_CLOEXEC) != 0;
    memcpy((void *)pointer, pair, sizeof(pair));
    return 0;
}

static long linux_socket_open(struct fd_table *table, int domain, unsigned type, int protocol)
{
    unsigned kind = type & ~(LINUX_SOCK_NONBLOCK | LINUX_SOCK_CLOEXEC);
    if (domain == LINUX_AF_UNIX) {
        if (kind != SOLIN_SOCK_STREAM)
            return -LINUX_ESOCKTNOSUPPORT;
        if (protocol && protocol != LINUX_AF_UNIX)
            return -LINUX_EPROTONOSUPPORT;
        int fd = find_fd(table, 0);
        struct fd_description *description = find_description(0);
        if (fd < 0 || !description)
            return -LINUX_EMFILE;
        *description = local_description(type);
        table->entries[fd] = description;
        table->close_on_exec[fd] = (type & LINUX_SOCK_CLOEXEC) != 0;
        return fd;
    }
    if (domain != SOLIN_AF_INET)
        return -LINUX_EAFNOSUPPORT;
    if (kind != SOLIN_SOCK_STREAM && kind != SOLIN_SOCK_DGRAM)
        return -LINUX_ESOCKTNOSUPPORT;
    if (protocol && protocol != (kind == SOLIN_SOCK_STREAM ? SOLIN_IPPROTO_TCP : SOLIN_IPPROTO_UDP))
        return -LINUX_EPROTONOSUPPORT;
    long fd = socket_open(table, domain, kind, protocol);
    if (fd < 0)
        return fd_linux_socket_result(fd, false);
    table->entries[fd]->flags = socket_flags(type);
    table->close_on_exec[fd] = (type & LINUX_SOCK_CLOEXEC) != 0;
    return fd;
}

static long linux_socket_address_in(uintptr_t pointer, uint32_t length, struct solin_sockaddr_in *out)
{
    struct linux_sockaddr_in address;
    if (length < sizeof(address))
        return -LINUX_EINVAL;
    if (!user_range(pointer, sizeof(address), false))
        return -LINUX_EFAULT;
    memcpy(&address, (const void *)pointer, sizeof(address));
    if (address.family != SOLIN_AF_INET)
        return -LINUX_EAFNOSUPPORT;
    *out = (struct solin_sockaddr_in){
        address.family, (uint16_t)address.port[0] << 8 | address.port[1],
        (uint32_t)address.address[0] << 24 | (uint32_t)address.address[1] << 16 |
        (uint32_t)address.address[2] << 8 | address.address[3],
    };
    return 0;
}

static long linux_socket_output_size(uintptr_t pointer, uintptr_t length, unsigned size)
{
    int32_t capacity;
    if (!user_range(length, sizeof(capacity), true))
        return -LINUX_EFAULT;
    memcpy(&capacity, (const void *)length, sizeof(capacity));
    if (capacity < 0)
        return -LINUX_EINVAL;
    if ((unsigned)capacity < size)
        size = capacity;
    return user_range(pointer, size, true) ? (long)size : -LINUX_EFAULT;
}

static long local_name_in(struct unix_name *name, uintptr_t pointer, unsigned length)
{
    unsigned family_size = sizeof(name->family);
    if (length <= family_size || length > sizeof(*name))
        return -LINUX_EINVAL;
    if (!user_range(pointer, length, false))
        return -LINUX_EFAULT;
    *name = (struct unix_name){0};
    memcpy(name, (const void *)pointer, length);
    if (name->family != LINUX_AF_UNIX)
        return -LINUX_EAFNOSUPPORT;
    if (!name->path[0])
        return -LINUX_EOPNOTSUPP;
    for (unsigned i = 1; i < sizeof(name->path); ++i)
        if (!name->path[i])
            return 0;
    return -LINUX_ENAMETOOLONG;
}

static unsigned local_name_size(const struct unix_name *name)
{
    return sizeof(name->family) + (name->path[0] ? strlen(name->path) + 1 : 0);
}

static void local_name_out(uintptr_t pointer, uintptr_t length, unsigned count,
                           const struct unix_name *name)
{
    uint32_t size = local_name_size(name);
    if (count)
        memcpy((void *)pointer, name, count);
    memcpy((void *)length, &size, sizeof(size));
}

static long local_bind(struct fd_description *description, const struct unix_name *name,
                       unsigned cwd, unsigned umask)
{
    if (description->local.slot < FILE_COUNT || description->local.input)
        return -LINUX_EINVAL;
    long slot = linux_socket_path(cwd, name->path, true, umask);
    if (slot < 0)
        return slot;
    if (!store_stream_hold(slot))
        return -LINUX_EIO;
    description->local.slot = slot;
    description->local.name = *name;
    bound_sockets[slot] = description;
    return 0;
}

static long local_connect(struct fd_description *description, const struct unix_name *name,
                          unsigned cwd)
{
    description->local.connect_slot = NO_SLOT;
    if (description->local.backlog)
        return -LINUX_EINVAL;
    if (description->local.input)
        return -LINUX_EISCONN;
    long slot = linux_socket_path(cwd, name->path, false, 0);
    if (slot < 0)
        return slot;
    struct fd_description *listener = bound_sockets[slot];
    if (!listener || !listener->local.backlog)
        return -LINUX_ECONNREFUSED;
    if (listener->local.waiting >= listener->local.backlog) {
        if (description->flags & FD_NONBLOCK)
            return -LINUX_EAGAIN;
        description->local.connect_slot = slot;
        return SOLIN_FD_BLOCKED;
    }
    struct fd_description *pending = find_description(0);
    if (!pending)
        return -LINUX_ENFILE;
    *pending = local_description(0);
    if (!local_connect_pair(description, pending)) {
        pending->refs = 0;
        return -LINUX_ENOBUFS;
    }
    description->local.credentials = listener->local.credentials;
    description->local.peer_name = listener->local.name;
    pending->local.credentials = local_credentials();
    pending->local.name = listener->local.name;
    pending->local.peer_name = description->local.name;
    if (listener->local.last)
        listener->local.last->local.next = pending;
    else
        listener->local.first = pending;
    listener->local.last = pending;
    ++listener->local.waiting;
    return 0;
}

static long local_accept(struct fd_table *table, struct fd_description *listener,
                         uintptr_t pointer, uintptr_t length, unsigned flags)
{
    if (!listener->local.backlog || flags & ~(LINUX_SOCK_NONBLOCK | LINUX_SOCK_CLOEXEC))
        return -LINUX_EINVAL;
    struct fd_description *pending = listener->local.first;
    if (!pending)
        return fd_linux_socket_result(SOLIN_FD_BLOCKED, listener->flags & FD_NONBLOCK);
    int fd = find_fd(table, 0);
    if (fd < 0)
        return -LINUX_EMFILE;
    long size = pointer ? linux_socket_output_size(pointer, length,
                                                   local_name_size(&pending->local.peer_name)) : 0;
    if (size < 0)
        return size;
    listener->local.first = pending->local.next;
    if (!--listener->local.waiting)
        listener->local.last = NULL;
    pending->local.next = NULL;
    pending->flags = socket_flags(flags);
    table->entries[fd] = pending;
    table->close_on_exec[fd] = (flags & LINUX_SOCK_CLOEXEC) != 0;
    if (pointer)
        local_name_out(pointer, length, size, &pending->local.peer_name);
    return fd;
}

static void linux_socket_address_out(uintptr_t pointer, uintptr_t length, size_t count,
                                     const struct solin_sockaddr_in *address)
{
    const struct linux_sockaddr_in out = {
        .family = address->family,
        .port = {address->port >> 8, address->port},
        .address = {address->address >> 24, address->address >> 16, address->address >> 8,
                    address->address},
    };
    uint32_t size = sizeof(out);
    if (count)
        memcpy((void *)pointer, &out, count);
    memcpy((void *)length, &size, sizeof(size));
}

static long linux_socket_option(struct fd_description *description, bool get, int level, int name,
                                uintptr_t pointer, uintptr_t length)
{
    bool stream = description->kind == TCP_SOCKET;
    bool local = description->kind == LOCAL_SOCKET;
    bool no_delay = stream && level == SOLIN_IPPROTO_TCP && name == LINUX_TCP_NODELAY;
    bool reuse_address = stream && level == LINUX_SOL_SOCKET && name == LINUX_SO_REUSEADDR;
    if (!get) {
        if (!no_delay && !reuse_address)
            return -LINUX_ENOPROTOOPT;
        if (length < sizeof(int))
            return -LINUX_EINVAL;
        if (!user_range(pointer, sizeof(int), false))
            return -LINUX_EFAULT;
        int enabled;
        memcpy(&enabled, (const void *)pointer, sizeof(enabled));
        if (reuse_address) {
            tcp_set_reuse_address(description->tcp, enabled != 0);
            return 0;
        }
        /* This stack sends writes immediately without Nagle's algorithm. */
        return enabled ? 0 : -LINUX_EOPNOTSUPP;
    }
    if (local && level == LINUX_SOL_SOCKET && name == LINUX_SO_PEERCRED) {
        if (!description->local.input)
            return -LINUX_ENOTCONN;
        long count = linux_socket_output_size(pointer, length, sizeof(struct peer_credentials));
        if (count < 0)
            return count;
        if (count)
            memcpy((void *)pointer, &description->local.credentials, count);
        uint32_t size = count;
        memcpy((void *)length, &size, sizeof(size));
        return 0;
    }
    if (!no_delay && !reuse_address && (level != LINUX_SOL_SOCKET ||
        (name != LINUX_SO_TYPE && name != LINUX_SO_ERROR &&
         name != LINUX_SO_PROTOCOL && name != LINUX_SO_DOMAIN)))
        return -LINUX_ENOPROTOOPT;
    uint32_t size = sizeof(int);
    long count = linux_socket_output_size(pointer, length, size);
    if (count < 0)
        return count;
    int value;
    if (no_delay)
        value = 1;
    else if (reuse_address)
        value = tcp_reuse_address(description->tcp);
    else if (name == LINUX_SO_ERROR)
        value = stream ? -fd_linux_socket_result(tcp_take_error(description->tcp), false) : 0;
    else if (name == LINUX_SO_TYPE)
        value = stream || local ? SOLIN_SOCK_STREAM : SOLIN_SOCK_DGRAM;
    else if (name == LINUX_SO_PROTOCOL)
        value = local ? 0 : stream ? SOLIN_IPPROTO_TCP : SOLIN_IPPROTO_UDP;
    else
        value = local ? LINUX_AF_UNIX : SOLIN_AF_INET;
    if (count)
        memcpy((void *)pointer, &value, count);
    size = count;
    memcpy((void *)length, &size, sizeof(size));
    return 0;
}

static long linux_socket_accept(struct fd_table *table, struct fd_description *listener,
                                uintptr_t address, uintptr_t length, unsigned flags)
{
    if (flags & ~(LINUX_SOCK_NONBLOCK | LINUX_SOCK_CLOEXEC))
        return -LINUX_EINVAL;
    long size = address ? linux_socket_output_size(address, length, sizeof(struct linux_sockaddr_in)) : 0;
    if (size < 0)
        return size;

    struct solin_sockaddr_in peer;
    long fd = socket_accept(table, listener->tcp, &peer);
    if (fd < 0)
        return fd_linux_socket_result(fd, (listener->flags & FD_NONBLOCK) != 0);
    table->entries[fd]->flags = SOLIN_FD_RDWR | (flags & LINUX_SOCK_NONBLOCK ? FD_NONBLOCK : 0);
    table->close_on_exec[fd] = (flags & LINUX_SOCK_CLOEXEC) != 0;
    if (address)
        linux_socket_address_out(address, length, size, &peer);
    return fd;
}

static long linux_socket_transfer(struct fd_description *description, bool sending,
                                  const uint64_t args[6])
{
    uintptr_t buffer = args[1], address = args[4], length = args[5];
    size_t count = args[2];
    unsigned flags = args[3];
    bool local = description->kind == LOCAL_SOCKET;
    bool stream = description->kind == TCP_SOCKET;
    bool peek = (flags & LINUX_MSG_PEEK) != 0;
    bool nonblocking = (description->flags & FD_NONBLOCK) || (flags & LINUX_MSG_DONTWAIT);
    if (flags & ~(LINUX_MSG_DONTWAIT | LINUX_MSG_NOSIGNAL | (sending ? 0 : LINUX_MSG_PEEK)))
        return -LINUX_EOPNOTSUPP;
    if (!stream && !local && count > SOLIN_UDP_MAX_PAYLOAD) {
        if (sending)
            return -LINUX_EMSGSIZE;
        count = SOLIN_UDP_MAX_PAYLOAD;
    }
    if (!user_range(buffer, count, !sending))
        return -LINUX_EFAULT;
    if (local) {
        if (!description->local.input)
            return -LINUX_ENOTCONN;
        if (sending && address)
            return -LINUX_EISCONN;
        if (!count)
            return 0;
        long result = sending ? pipe_write(description->local.output, (const void *)buffer, count) :
                                local_read(description->local.input, (void *)buffer, count, peek, NULL, NULL);
        return fd_linux_socket_result(result, nonblocking);
    }
    struct solin_sockaddr_in peer;
    long result;
    if (sending) {
        if (stream) {
            if (address)
                return -LINUX_EISCONN;
            result = tcp_write(description->tcp, (const void *)buffer, count);
        } else {
            if (address) {
                result = linux_socket_address_in(address, length, &peer);
                if (result < 0)
                    return result;
            }
            result = udp_send_buffered(description->udp, (const void *)buffer, count,
                                       address ? &peer : NULL);
            if (result == SOLIN_NET_NOT_CONNECTED)
                return -LINUX_EDESTADDRREQ;
        }
        return fd_linux_socket_result(result, nonblocking);
    }

    /* A stream's recvfrom has no source address. Use getpeername for it. */
    if (stream)
        return fd_linux_socket_result(tcp_read(description->tcp, (void *)buffer, count, peek),
                                      nonblocking);
    long size = address ? linux_socket_output_size(address, length, sizeof(struct linux_sockaddr_in)) : 0;
    if (size < 0)
        return size;
    result = udp_read(description->udp, (void *)buffer, count, &peer, peek);
    if (result == SOLIN_NET_NOT_BOUND)
        result = SOLIN_FD_BLOCKED;
    if (result >= 0 && address)
        linux_socket_address_out(address, length, size, &peer);
    return fd_linux_socket_result(result, nonblocking);
}

static long local_socket_syscall(struct fd_table *table, struct fd_description *description,
                                 unsigned cwd, unsigned umask, unsigned long call,
                                 const uint64_t args[6])
{
    switch (call) {
    case LINUX_SYS_BIND:
    case LINUX_SYS_CONNECT: {
        struct unix_name name;
        long result = local_name_in(&name, args[1], args[2]);
        if (result < 0)
            return result;
        return call == LINUX_SYS_BIND ? local_bind(description, &name, cwd, umask) :
                                        local_connect(description, &name, cwd);
    }
    case LINUX_SYS_LISTEN: {
        if (description->local.slot >= FILE_COUNT || description->local.input)
            return -LINUX_EINVAL;
        unsigned backlog = (unsigned)args[1];
        if (backlog >= LOCAL_SOCKET_PAIR_COUNT)
            backlog = LOCAL_SOCKET_PAIR_COUNT - 1;
        description->local.backlog = backlog + 1;
        description->local.credentials = local_credentials();
        return 0;
    }
    case LINUX_SYS_ACCEPT:
    case LINUX_SYS_ACCEPT4:
        return local_accept(table, description, args[1], args[2],
                            call == LINUX_SYS_ACCEPT4 ? args[3] : 0);
    case LINUX_SYS_GETSOCKNAME:
    case LINUX_SYS_GETPEERNAME: {
        bool peer = call == LINUX_SYS_GETPEERNAME;
        if (peer && !description->local.input)
            return -LINUX_ENOTCONN;
        const struct unix_name *name = peer ? &description->local.peer_name : &description->local.name;
        long size = linux_socket_output_size(args[1], args[2], local_name_size(name));
        if (size < 0)
            return size;
        local_name_out(args[1], args[2], size, name);
        return 0;
    }
    case LINUX_SYS_SENDTO:
    case LINUX_SYS_RECVFROM:
        return linux_socket_transfer(description, call == LINUX_SYS_SENDTO, args);
    case LINUX_SYS_SETSOCKOPT:
    case LINUX_SYS_GETSOCKOPT:
        return linux_socket_option(description, call == LINUX_SYS_GETSOCKOPT,
                                  args[1], args[2], args[3], args[4]);
    default:
        return -LINUX_EOPNOTSUPP;
    }
}

long fd_linux_socket_syscall(struct fd_table *table, unsigned cwd, unsigned umask,
                           unsigned long call, const uint64_t args[6])
{
    if (call == LINUX_SYS_SOCKET)
        return linux_socket_open(table, args[0], args[1], args[2]);
    if (call == LINUX_SYS_SOCKETPAIR)
        return linux_socket_pair(table, args[0], args[1], args[2], args[3]);
    struct fd_description *description = lookup(table, (int)args[0]);
    if (!description)
        return -LINUX_EBADF;
    if (description->kind == LOCAL_SOCKET)
        return local_socket_syscall(table, description, cwd, umask, call, args);
    bool stream = description->kind == TCP_SOCKET;
    if (!stream && description->kind != UDP_SOCKET)
        return -LINUX_ENOTSOCK;

    struct solin_sockaddr_in address;
    switch (call) {
    case LINUX_SYS_LISTEN:
        return stream ? fd_linux_socket_result(tcp_listen(description->tcp, (uint32_t)args[1]), false) :
                        -LINUX_EOPNOTSUPP;
    case LINUX_SYS_ACCEPT:
    case LINUX_SYS_ACCEPT4:
        return stream ? linux_socket_accept(table, description, args[1], args[2],
                                            call == LINUX_SYS_ACCEPT4 ? args[3] : 0) :
                        -LINUX_EOPNOTSUPP;
    case LINUX_SYS_BIND:
    case LINUX_SYS_CONNECT: {
        long result = linux_socket_address_in(args[1], args[2], &address);
        if (result < 0)
            return result;
        if (call == LINUX_SYS_BIND) {
            if (address.port && address.port < 1024 && process_user_id(true))
                return -LINUX_EACCES;
            result = stream ? tcp_bind(description->tcp, &address) : udp_bind(description->udp, &address);
        } else if (stream) {
            bool pending = !tcp_connect_ready(description->tcp);
            if (pending && (description->flags & FD_NONBLOCK))
                return -LINUX_EALREADY;
            result = tcp_connect(description->tcp, &address);
            if (result == SOLIN_FD_BLOCKED && (description->flags & FD_NONBLOCK))
                return -LINUX_EINPROGRESS;
        } else {
            result = udp_connect(description->udp, &address);
        }
        return fd_linux_socket_result(result, false);
    }
    case LINUX_SYS_GETSOCKNAME:
    case LINUX_SYS_GETPEERNAME: {
        bool peer = call == LINUX_SYS_GETPEERNAME;
        long result = stream ? tcp_address(description->tcp, peer, &address) :
                               udp_address(description->udp, peer, &address);
        if (result < 0)
            return fd_linux_socket_result(result, false);
        long size = linux_socket_output_size(args[1], args[2], sizeof(struct linux_sockaddr_in));
        if (size < 0)
            return size;
        linux_socket_address_out(args[1], args[2], size, &address);
        return 0;
    }
    case LINUX_SYS_SENDTO:
    case LINUX_SYS_RECVFROM:
        return linux_socket_transfer(description, call == LINUX_SYS_SENDTO, args);
    case LINUX_SYS_SETSOCKOPT:
    case LINUX_SYS_GETSOCKOPT:
        return linux_socket_option(description, call == LINUX_SYS_GETSOCKOPT,
                                   args[1], args[2], args[3], args[4]);
    default:
        return -LINUX_ENOSYS;
    }
}

bool fd_linux_socket_ready(const struct fd_table *table, unsigned long call, int fd)
{
    if (call != LINUX_SYS_CONNECT && call != LINUX_SYS_SENDTO && call != LINUX_SYS_RECVFROM &&
        call != LINUX_SYS_ACCEPT && call != LINUX_SYS_ACCEPT4)
        return false;
    const struct fd_description *description = lookup(table, fd);
    if (!description)
        return true;
    if (call == LINUX_SYS_CONNECT) {
        if (description->kind == LOCAL_SOCKET && description->local.connect_slot < FILE_COUNT) {
            unsigned slot = description->local.connect_slot;
            const struct fd_description *listener = bound_sockets[slot];
            return !listener || !store_files()[slot].name[0] ||
                   listener->local.waiting < listener->local.backlog;
        }
        return description->kind != TCP_SOCKET || tcp_connect_ready(description->tcp);
    }
    if (call == LINUX_SYS_ACCEPT || call == LINUX_SYS_ACCEPT4) {
        if (description->kind == LOCAL_SOCKET)
            return !description->local.backlog || description->local.waiting;
        return description->kind != TCP_SOCKET || tcp_accept_ready(description->tcp);
    }
    bool sending = call == LINUX_SYS_SENDTO;
    if (description->kind == LOCAL_SOCKET) {
        const struct pipe *pipe = sending ? description->local.output : description->local.input;
        if (!pipe)
            return true;
        return sending ? !pipe->reader || pipe->length < PIPE_BYTES : !pipe->writer || pipe->length;
    }
    if (description->kind == TCP_SOCKET)
        return tcp_ready(description->tcp, sending);
    if (description->kind == UDP_SOCKET)
        return sending ? udp_write_ready(description->udp) : udp_ready(description->udp);
    return true;
}

bool fd_listens_on(const struct fd_table *table, unsigned port)
{
    for (unsigned i = 0; i < SOLIN_FD_MAX; ++i) {
        const struct fd_description *fd = table->entries[i];
        if (fd && fd->kind == TCP_SOCKET && tcp_listens_on(fd->tcp, port))
            return true;
    }
    return false;
}

bool fd_has_dhcp_client(const struct fd_table *table)
{
    for (unsigned i = 0; i < SOLIN_FD_MAX; ++i) {
        const struct fd_description *fd = table->entries[i];
        if (fd && fd->kind == UDP_SOCKET && udp_is_dhcp_client(fd->udp))
            return true;
    }
    return false;
}

bool fd_socket_ready(const struct fd_table *table, int fd, unsigned long call)
{
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return true;
    if (call == SOLIN_SYS_RECVFROM && description->kind == UDP_SOCKET)
        return udp_ready(description->udp);
    if (call == SOLIN_SYS_ACCEPT && description->kind == TCP_SOCKET)
        return tcp_accept_ready(description->tcp);
    if (call == SOLIN_SYS_CONNECT && description->kind == TCP_SOCKET)
        return tcp_connect_ready(description->tcp);
    return true;
}
