/* Included by fd.c. A queued SCM_RIGHTS record owns one reference to each
   description until the receiver consumes the associated stream bytes. */
struct queued_rights {
    struct queued_rights *next;
    unsigned start, bytes, count;
    struct fd_description *descriptions[FD_RIGHTS_MAX];
};
static struct queued_rights rights_records[64];
_Static_assert((unsigned)FD_LOCAL_TRANSFER_MAX == PIPE_BYTES, "local stream buffer size");

static void release_rights(struct pipe *pipe)
{
    struct queued_rights *record = pipe->rights;
    pipe->rights = record->next;
    for (unsigned i = 0; i < record->count; ++i)
        drop_description(record->descriptions[i]);
    record->count = 0;
}

static void local_drop_rights(struct pipe *pipe)
{
    while (pipe && pipe->rights)
        release_rights(pipe);
}

static long local_read(struct pipe *pipe, void *buffer, size_t count, bool peek,
                       struct fd_table *table, struct fd_rights *rights)
{
    if (!pipe)
        return SOLIN_NET_NOT_CONNECTED;
    struct queued_rights *record = pipe->rights;
    if (record) {
        unsigned ahead = (record->start + PIPE_BYTES - pipe->head) % PIPE_BYTES;
        if (count > ahead) {
            /* Stop at the end of the send carrying this control message. */
            if (count > ahead + record->bytes)
                count = ahead + record->bytes;
            if (rights) {
                for (unsigned i = 0; i < record->count; ++i) {
                    int dest = find_fd(table, 0);
                    if (dest < 0 || rights->count >= rights->capacity) {
                        rights->truncated = true;
                        break;
                    }
                    duplicate_description(table, record->descriptions[i], dest);
                    table->close_on_exec[dest] = rights->cloexec;
                    rights->fd[rights->count++] = dest;
                }
            }
            if (!peek)
                release_rights(pipe);
        }
    }
    return pipe_read(pipe, buffer, count, peek);
}

bool fd_is_local_stream(const struct fd_table *table, int fd)
{
    const struct fd_description *d = lookup(table, fd);
    return d && d->kind == LOCAL_SOCKET;
}

long fd_linux_local_message(struct fd_table *table, int fd, bool send, void *bytes, size_t count,
                            unsigned flags, struct fd_rights *rights)
{
    struct fd_description *d = lookup(table, fd);
    struct pipe *pipe = send ? d->local.output : d->local.input;
    if (!pipe)
        return -LINUX_ENOTCONN;
    bool nonblocking = (flags & LINUX_MSG_DONTWAIT) || (d->flags & FD_NONBLOCK);
    if (!send)
        return !count ? 0 : fd_linux_socket_result(
            local_read(pipe, bytes, count, flags & LINUX_MSG_PEEK, table, rights), nonblocking);

    struct queued_rights *record = NULL;
    if (rights->count) {
        for (unsigned i = 0; i < rights->count; ++i) {
            struct fd_description *item = lookup(table, rights->fd[i]);
            if (!item)
                return -LINUX_EBADF;
            /* Local sockets can hold other in-flight descriptions. Keeping
               them out of SCM_RIGHTS avoids uncollectable reference cycles. */
            if (item->kind == LOCAL_SOCKET)
                return -LINUX_EOPNOTSUPP;
        }
        if (!count)
            return 0;
        for (unsigned i = 0; i < sizeof(rights_records) / sizeof(*rights_records); ++i)
            if (!rights_records[i].count) {
                record = &rights_records[i];
                break;
            }
        if (!record)
            return -LINUX_ENOBUFS;
    }
    if (!count)
        return 0;
    unsigned start = (pipe->head + pipe->length) % PIPE_BYTES;
    long sent = pipe_write(pipe, bytes, count);
    if (sent > 0 && record) {
        record->start = start;
        record->bytes = sent;
        record->count = rights->count;
        record->next = NULL;
        for (unsigned i = 0; i < record->count; ++i) {
            struct fd_description *item = lookup(table, rights->fd[i]);
            record->descriptions[i] = item;
            if (!is_console(item))
                ++item->refs;
        }
        struct queued_rights **tail = &pipe->rights;
        while (*tail)
            tail = &(*tail)->next;
        *tail = record;
    }
    return fd_linux_socket_result(sent, nonblocking);
}
