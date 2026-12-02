#include "fd.h"
#include "fd_abi.h"
#include "file_syscalls.h"
#include "kernel_boot.h"
#include "linux_terminal.h"
#include "procfs.h"
#include "solin.h"
#include "store.h"
#include "tcp.h"
#include "udp.h"
#include "user_abi.h"
#include <string.h>

enum { DESCRIPTION_COUNT = SOLIN_PROCESS_MAX * SOLIN_FD_MAX, PIPE_COUNT = 16, PIPE_BYTES = 4096 };
enum fd_kind {
    REGULAR, DIRECTORY, CONSOLE_IN, CONSOLE_OUT, PIPE_IN, PIPE_OUT, UDP_SOCKET, TCP_SOCKET,
    SERVICE_LOG, PROC_FILE, PROC_DIRECTORY
};

struct pipe {
    bool reader, writer;
    unsigned head, length;
    char data[PIPE_BYTES];
};

struct service_log {
    unsigned head, length;
    char data[SOLIN_SERVICE_LOG_MAX];
};

/* Inherited descriptors retain the open description, sharing its offset or
   pipe endpoint with the parent and any other process that inherited it. */
struct fd_description {
    enum fd_kind kind;
    unsigned refs, flags;
    union {
        struct { uint64_t offset; unsigned slot; uint32_t modified; bool executable; } file;
        struct { uint64_t offset; procfs_node node; } proc;
        struct pipe *pipe;
        struct udp_socket *udp;
        struct tcp_socket *tcp;
        struct service_log *log;
    };
};

static struct fd_description descriptions[DESCRIPTION_COUNT];
static struct pipe pipes[PIPE_COUNT];
static struct service_log service_logs[SOLIN_SERVICE_MAX];
static struct fd_description console_in = {.kind = CONSOLE_IN};
static struct fd_description console_out = {.kind = CONSOLE_OUT, .flags = SOLIN_FD_WRONLY};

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

long fd_close(struct fd_table *table, int fd)
{
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    table->entries[fd] = NULL;
    table->close_on_exec[fd] = false;
    if (is_console(description) || --description->refs)
        return 0;
    switch (description->kind) {
    case REGULAR:
    case DIRECTORY: store_stream_drop(description->file.slot); break;
    case PIPE_IN: description->pipe->reader = false; break;
    case PIPE_OUT: description->pipe->writer = false; break;
    case UDP_SOCKET: udp_close(description->udp); break;
    case TCP_SOCKET: tcp_close(description->tcp); break;
    default: break;
    }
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

long fd_open_file(struct fd_table *table, const struct path *path, unsigned flags)
{
    if (store_directory(path->slot))
        return SOLIN_FILE_IS_DIRECTORY;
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
        if (!store_write_file(path, "", 0, false, wall_seconds()))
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
        .file = {.slot = slot, .modified = store_modified(slot), .executable = store_executable(slot)}};
    table->entries[fd] = description;
    return fd;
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
        .file = {.slot = slot, .modified = store_modified(slot)}};
    table->entries[fd] = description;
    return fd;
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
    case PIPE_IN:
    case PIPE_OUT: info->type = FD_PIPE; break;
    case UDP_SOCKET:
    case TCP_SOCKET: info->type = FD_SOCKET; break;
    case SERVICE_LOG: info->type = FD_LOG; break;
    case PROC_FILE:
    case PROC_DIRECTORY:
        info->type = description->kind == PROC_FILE ? FD_PROC_FILE : FD_PROC_DIRECTORY;
        info->proc_node = description->proc.node;
        break;
    }
    if (info->type == FD_FILE || info->type == FD_DIRECTORY) {
        info->slot = description->file.slot;
        info->modified = info->slot < FILE_COUNT && !store_files()[info->slot].name[0]
            ? description->file.modified : store_modified(info->slot);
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

long fd_seek(struct fd_table *table, int fd, int64_t offset, unsigned whence)
{
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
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
            FILE_COUNT + 2u + (description->file.slot == ROOT_SLOT) :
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

static long pipe_read(struct pipe *pipe, void *buffer, size_t count)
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
    pipe->head = (pipe->head + count) % PIPE_BYTES;
    pipe->length -= count;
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

long fd_read(struct fd_table *table, int fd, void *buffer, size_t count, bool console_input)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || description->kind == CONSOLE_OUT || description->kind == PIPE_OUT ||
        description->kind == UDP_SOCKET || description->kind == SERVICE_LOG ||
        (description->kind == REGULAR && (description->flags & SOLIN_FD_WRONLY)))
        return SOLIN_FD_BAD_FD;
    if (description->kind == DIRECTORY || description->kind == PROC_DIRECTORY)
        return SOLIN_FILE_IS_DIRECTORY;
    if (!count)
        return 0;
    if (description->kind == CONSOLE_IN) {
        if (!console_input || !console_read_ready(count))
            return SOLIN_FD_BLOCKED;
        return console_read_input(buffer, count);
    }
    if (description->kind == PIPE_IN)
        return pipe_read(description->pipe, buffer, count);
    if (description->kind == TCP_SOCKET)
        return tcp_read(description->tcp, buffer, count);
    uint64_t *offset = description->kind == PROC_FILE ? &description->proc.offset : &description->file.offset;
    long bytes = fd_pread(table, fd, buffer, count, *offset);
    if (bytes > 0)
        *offset += bytes;
    return bytes;
}

long fd_file_pread(struct fd_table *table, int fd, void *buffer, size_t count, uint64_t offset)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || (description->flags & SOLIN_FD_WRONLY))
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
    if (description && description->kind == PROC_FILE)
        return count ? procfs_read(description->proc.node, buffer, count, offset) : 0;
    return fd_file_pread(table, fd, buffer, count, offset);
}

static struct fd_description *writable_description(const struct fd_table *table, int fd)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || description->kind == CONSOLE_IN || description->kind == PIPE_IN ||
        description->kind == UDP_SOCKET || description->kind == DIRECTORY ||
        description->kind == PROC_FILE || description->kind == PROC_DIRECTORY ||
        (description->kind == REGULAR && !(description->flags & (SOLIN_FD_WRONLY | SOLIN_FD_RDWR))))
        return NULL;
    return description;
}

bool fd_can_write(const struct fd_table *table, int fd)
{
    return writable_description(table, fd) != NULL;
}

long fd_write(struct fd_table *table, int fd, const void *buffer, size_t count)
{
    struct fd_description *description = writable_description(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    if (!count)
        return 0;
    if (description->kind == CONSOLE_OUT) {
        for (size_t i = 0; i < count; ++i)
            console_terminal_putc(((const char *)buffer)[i]);
        return count;
    }
    if (description->kind == PIPE_OUT)
        return pipe_write(description->pipe, buffer, count);
    if (description->kind == TCP_SOCKET)
        return tcp_write(description->tcp, buffer, count);
    if (description->kind == SERVICE_LOG) {
        service_log_write(description->log, buffer, count);
        return count;
    }

    unsigned slot = description->file.slot;
    uint64_t offset = (description->flags & SOLIN_FD_APPEND) ?
        store_stream_size(slot) : description->file.offset;
    if (offset >= FILE_MAX)
        return SOLIN_FILE_FULL;
    if (count > FILE_MAX - offset)
        count = FILE_MAX - offset;
    if (store_service_data_frozen(slot))
        return SOLIN_FILE_BUSY;
    if (!store_stream_write(slot, buffer, offset, count, wall_seconds()))
        return file_mutation_error();
    description->file.offset = offset + count;
    return count;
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
    if (!writing && description->kind == CONSOLE_IN)
        return console_input && console_input_ready();
    if (description->kind == TCP_SOCKET)
        return tcp_ready(description->tcp, writing);
    return true;
}

unsigned fd_linux_poll(struct fd_table *table, int fd, unsigned events, bool console_input)
{
    enum {
        POLLIN = 0x001, POLLOUT = 0x004, POLLERR = 0x008, POLLHUP = 0x010, POLLNVAL = 0x020,
        POLLRDNORM = 0x040, POLLWRNORM = 0x100,
    };
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return fd < 0 ? 0 : POLLNVAL;

    unsigned available = POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM;
    switch (description->kind) {
    case CONSOLE_IN:
        available = console_input && console_poll_ready() ? POLLIN | POLLRDNORM : 0;
        break;
    case CONSOLE_OUT:
        available = POLLOUT | POLLWRNORM;
        break;
    case PIPE_IN:
        available = description->pipe->length ? POLLIN | POLLRDNORM : 0;
        if (!description->pipe->writer)
            available |= POLLHUP;
        break;
    case PIPE_OUT:
        available = description->pipe->length < PIPE_BYTES ? POLLOUT | POLLWRNORM : 0;
        if (!description->pipe->reader)
            available |= POLLERR;
        break;
    case TCP_SOCKET:
        available = 0;
        if (tcp_ready(description->tcp, false))
            available |= POLLIN | POLLRDNORM;
        if (tcp_ready(description->tcp, true))
            available |= POLLOUT | POLLWRNORM;
        break;
    case UDP_SOCKET:
        available = POLLOUT | POLLWRNORM;
        if (udp_ready(description->udp))
            available |= POLLIN | POLLRDNORM;
        break;
    default:
        break;
    }
    return available & (events | POLLERR | POLLHUP);
}

long fd_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                uintptr_t a2, bool console_input)
{
    if (call == SOLIN_SYS_FD_OPEN) {
        struct path path;
        long result = user_path(a0, false, &path);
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
    case SOLIN_SYS_FD_READ:
        if (user_range(a1, a2, true))
            return fd_read(table, a0, (void *)a1, a2, console_input);
        return SOLIN_FILE_INVALID;
    case SOLIN_SYS_FD_WRITE:
        if (user_range(a1, a2, false))
            return fd_write(table, a0, (const void *)a1, a2);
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
        return description ? is_console(description) : SOLIN_FD_BAD_FD;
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

static long socket_accept(struct fd_table *table, struct tcp_socket *listener, uintptr_t address)
{
    struct solin_sockaddr_in peer;
    if (address && !user_range(address, sizeof(peer), true))
        return SOLIN_NET_INVALID;
    int fd = find_fd(table, 0);
    struct fd_description *description = find_description(0);
    if (fd < 0 || !description)
        return SOLIN_FD_TABLE_FULL;

    struct tcp_socket *accepted;
    long result = tcp_accept(listener, &accepted, &peer);
    if (result < 0)
        return result;
    *description = (struct fd_description){.kind = TCP_SOCKET, .refs = 1, .tcp = accepted};
    table->entries[fd] = description;
    if (address)
        memcpy((void *)address, &peer, sizeof(peer));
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
        long result = udp_read(description->udp, (void *)a1, count, &peer);
        if (result >= 0 && a3)
            memcpy((void *)a3, &peer, sizeof(peer));
        return result;
    }
    case SOLIN_SYS_LISTEN:
        if (description->kind != TCP_SOCKET || a1 > 0x7fffffffu)
            return SOLIN_NET_INVALID;
        return tcp_listen(description->tcp, a1);
    case SOLIN_SYS_ACCEPT:
        if (description->kind != TCP_SOCKET)
            return SOLIN_NET_INVALID;
        return socket_accept(table, description->tcp, a1);
    case SOLIN_SYS_CONNECT:
        if (description->kind != TCP_SOCKET || !user_range(a1, sizeof(peer), false))
            return SOLIN_NET_INVALID;
        memcpy(&peer, (const void *)a1, sizeof(peer));
        return tcp_connect(description->tcp, &peer);
    default:
        return SOLIN_NET_INVALID;
    }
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
