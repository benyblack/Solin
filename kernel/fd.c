#include "fd.h"
#include "fd_abi.h"
#include "file_syscalls.h"
#include "kernel_boot.h"
#include "solin.h"
#include "store.h"
#include "user_abi.h"
#include <string.h>

enum { DESCRIPTION_COUNT = SOLIN_PROCESS_MAX * SOLIN_FD_MAX, PIPE_COUNT = 16, PIPE_BYTES = 4096 };
enum fd_kind { REGULAR, CONSOLE_IN, CONSOLE_OUT, PIPE_IN, PIPE_OUT };

struct pipe {
    bool reader, writer;
    unsigned head, length;
    char data[PIPE_BYTES];
};

/* Inherited descriptors retain the open description, sharing its offset or
   pipe endpoint with the parent and any other process that inherited it. */
struct fd_description {
    enum fd_kind kind;
    unsigned refs;
    union {
        struct { unsigned slot, offset, flags; } file;
        struct pipe *pipe;
    };
};

static struct fd_description descriptions[DESCRIPTION_COUNT];
static struct pipe pipes[PIPE_COUNT];
static struct fd_description console_in = {.kind = CONSOLE_IN};
static struct fd_description console_out = {.kind = CONSOLE_OUT};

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

long fd_close(struct fd_table *table, int fd)
{
    struct fd_description *description = lookup(table, fd);
    if (!description)
        return SOLIN_FD_BAD_FD;
    table->entries[fd] = NULL;
    if (is_console(description) || --description->refs)
        return 0;
    switch (description->kind) {
    case REGULAR: store_stream_drop(description->file.slot); break;
    case PIPE_IN: description->pipe->reader = false; break;
    case PIPE_OUT: description->pipe->writer = false; break;
    default: break;
    }
    return 0;
}

void fd_close_all(struct fd_table *table)
{
    for (int i = 0; i < SOLIN_FD_MAX; ++i)
        if (table->entries[i])
            fd_close(table, i);
}

static long open_path(struct fd_table *table, const struct path *path, unsigned long flags)
{
    const unsigned access = SOLIN_FD_WRONLY | SOLIN_FD_RDWR;
    const unsigned modes = SOLIN_FD_CREAT | SOLIN_FD_TRUNC | SOLIN_FD_APPEND;
    if ((flags & ~(unsigned long)(access | modes)) || (flags & access) == access ||
        ((flags & (SOLIN_FD_TRUNC | SOLIN_FD_APPEND)) && !(flags & access)))
        return SOLIN_FILE_INVALID;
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
    *description = (struct fd_description){.kind = REGULAR, .refs = 1,
        .file = {.slot = slot, .flags = flags}};
    table->entries[fd] = description;
    return fd;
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
        *output = (struct fd_description){.kind = PIPE_OUT, .refs = 1, .pipe = pipe};
        table->entries[reader] = input;
        table->entries[writer] = output;
        out[0] = reader;
        out[1] = writer;
        return 0;
    }
    return SOLIN_FD_TABLE_FULL;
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
        (description->kind == REGULAR && (description->file.flags & SOLIN_FD_WRONLY)))
        return SOLIN_FD_BAD_FD;
    if (!count)
        return 0;
    if (description->kind == CONSOLE_IN) {
        if (!console_input || !console_input_ready())
            return SOLIN_FD_BLOCKED;
        return console_read_input(buffer, count);
    }
    if (description->kind == PIPE_IN)
        return pipe_read(description->pipe, buffer, count);

    if (count > FILE_MAX)
        count = FILE_MAX;
    int bytes = store_stream_read(description->file.slot, buffer, description->file.offset, count);
    if (bytes < 0)
        return SOLIN_FILE_IO;
    description->file.offset += bytes;
    return bytes;
}

long fd_write(struct fd_table *table, int fd, const void *buffer, size_t count)
{
    struct fd_description *description = lookup(table, fd);
    if (!description || description->kind == CONSOLE_IN || description->kind == PIPE_IN ||
        (description->kind == REGULAR && !(description->file.flags & (SOLIN_FD_WRONLY | SOLIN_FD_RDWR))))
        return SOLIN_FD_BAD_FD;
    if (!count)
        return 0;
    if (description->kind == CONSOLE_OUT) {
        for (size_t i = 0; i < count; ++i)
            console_putc(((const char *)buffer)[i]);
        return count;
    }
    if (description->kind == PIPE_OUT)
        return pipe_write(description->pipe, buffer, count);

    unsigned slot = description->file.slot;
    unsigned offset = (description->file.flags & SOLIN_FD_APPEND) ?
        store_stream_size(slot) : description->file.offset;
    if (offset >= FILE_MAX)
        return SOLIN_FILE_FULL;
    if (count > FILE_MAX - offset)
        count = FILE_MAX - offset;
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
    return true;
}

long fd_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                uintptr_t a2, bool console_input)
{
    if (call == SOLIN_SYS_FD_OPEN) {
        struct path path;
        long result = user_path(a0, false, &path);
        if (result < 0)
            return result;
        if (a1 != SOLIN_FD_RDONLY && kernel_boot_protected(&path))
            return SOLIN_FILE_BUSY;
        return open_path(table, &path, a1);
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
    case SOLIN_SYS_FD_ISATTY: {
        struct fd_description *description = lookup(table, a0);
        return description ? is_console(description) : SOLIN_FD_BAD_FD;
    }
    default:
        return SOLIN_FILE_INVALID;
    }
}
