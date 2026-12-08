/* AArch64 Linux socket ancillary data, included after import_iov in linux_files.c. */
struct linux_cmsghdr {
    uint64_t length;
    int32_t level, type;
};
_Static_assert(sizeof(struct linux_cmsghdr) == 16, "Linux cmsghdr layout");

enum { SCM_LEVEL_SOCKET = 1, SCM_RIGHTS_TYPE = 1 };

static long import_rights(const struct linux_msghdr *msg, struct fd_rights *rights)
{
    size_t left = msg->control_size;
    uintptr_t next = msg->control;
    if (left && !user_range(next, left, false))
        return -LINUX_EFAULT;
    while (left >= sizeof(struct linux_cmsghdr)) {
        struct linux_cmsghdr header;
        memcpy(&header, (const void *)next, sizeof(header));
        if (header.length < sizeof(header) || header.length > left)
            return -LINUX_EINVAL;
        if (header.level != SCM_LEVEL_SOCKET || header.type != SCM_RIGHTS_TYPE)
            return -LINUX_EOPNOTSUPP;
        size_t bytes = header.length - sizeof(header);
        if (bytes % sizeof(int) || bytes > (FD_RIGHTS_MAX - rights->count) * sizeof(int))
            return -LINUX_EINVAL;
        memcpy(&rights->fd[rights->count], (const void *)(next + sizeof(header)), bytes);
        rights->count += bytes / sizeof(int);
        size_t aligned = (header.length + 7) & ~(size_t)7;
        if (aligned >= left)
            break;
        next += aligned;
        left -= aligned;
    }
    return 0;
}

/* The scheduler serializes syscalls. Import vectors and stage one stream-buffer
   worth of payload so overlapping userspace vectors cannot change the syscall. */
static long linux_local_msg(struct fd_table *table, int fd, uintptr_t address, unsigned flags,
                            bool sending)
{
    static unsigned char payload[FD_LOCAL_TRANSFER_MAX];
    if (flags & ~(LINUX_MSG_DONTWAIT | (sending ? LINUX_MSG_NOSIGNAL : LINUX_MSG_PEEK | LINUX_MSG_CMSG_CLOEXEC)))
        return -LINUX_EOPNOTSUPP;
    struct linux_msghdr msg;
    if (!user_range(address, sizeof(msg), !sending))
        return -LINUX_EFAULT;
    memcpy(&msg, (const void *)address, sizeof(msg));
    if (sending && msg.name)
        return -LINUX_EISCONN;
    long total = import_iov(msg.iov, msg.iov_count, sending);
    if (total < 0)
        return total;
    size_t count = (size_t)total < sizeof(payload) ? (size_t)total : sizeof(payload);
    struct fd_rights rights = {0};
    if (sending) {
        long error = import_rights(&msg, &rights);
        if (error < 0)
            return error;
        size_t offset = 0;
        for (unsigned i = 0; i < msg.iov_count && offset < count; ++i) {
            size_t take = vectors[i].size < count - offset ? vectors[i].size : count - offset;
            memcpy(payload + offset, (const void *)vectors[i].base, take);
            offset += take;
        }
    } else {
        if (msg.control_size && !user_range(msg.control, msg.control_size, true))
            return -LINUX_EFAULT;
        if (msg.control_size > sizeof(struct linux_cmsghdr)) {
            size_t room = (msg.control_size - sizeof(struct linux_cmsghdr)) / sizeof(int);
            rights.capacity = room < FD_RIGHTS_MAX ? room : FD_RIGHTS_MAX;
        }
        rights.cloexec = (flags & LINUX_MSG_CMSG_CLOEXEC) != 0;
    }
    long result = fd_linux_local_message(table, fd, sending, payload, count, flags, &rights);
    if (sending || result < 0)
        return result;
    size_t offset = 0;
    for (unsigned i = 0; i < msg.iov_count && offset < (size_t)result; ++i) {
        size_t left = result - offset;
        size_t take = vectors[i].size < left ? vectors[i].size : left;
        memcpy((void *)vectors[i].base, payload + offset, take);
        offset += take;
    }
    size_t used = 0;
    if (rights.count) {
        size_t bytes = rights.count * sizeof(int);
        struct linux_cmsghdr header = {sizeof(header) + bytes, SCM_LEVEL_SOCKET, SCM_RIGHTS_TYPE};
        memcpy((void *)msg.control, &header, sizeof(header));
        memcpy((void *)(msg.control + sizeof(header)), rights.fd, bytes);
        used = (header.length + 7) & ~(size_t)7;
        if (used > msg.control_size)
            used = msg.control_size;
    }
    msg.name_length = 0;
    msg.control_size = used;
    msg.flags = rights.truncated ? LINUX_MSG_CTRUNC : 0;
    memcpy((void *)address, &msg, sizeof(msg));
    return result;
}
