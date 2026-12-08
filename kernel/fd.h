#ifndef SOLIN_KERNEL_FD_H
#define SOLIN_KERNEL_FD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SOLIN_FD_MAX = 16, SOLIN_FD_BLOCKED = -1000 };
enum { FD_NOT_SEEKABLE = -1002, FD_NONBLOCK = 32, FD_PATH_ONLY = 64 };
enum { FD_LOCK_CONFLICT = -1003, FD_LOCK_FULL = -1004, FD_LOCK_OVERFLOW = -1005 };
enum { FD_PTY_IO_ERROR = -1006, FD_PTY_FULL = -1007 };
enum { FD_NOT_CONNECTED = -1008 };
enum fd_lock_type { FD_LOCK_READ, FD_LOCK_WRITE, FD_LOCK_UNLOCK };
struct fd_lock_range {
    enum fd_lock_type type;
    unsigned whence;
    int64_t start, length;
    uint64_t pid;
};

struct fd_description;
struct pty;
struct fd_table {
    struct fd_description *entries[SOLIN_FD_MAX];
    bool close_on_exec[SOLIN_FD_MAX];
};
enum fd_type {
    FD_FILE, FD_DIRECTORY, FD_TERMINAL, FD_PIPE, FD_SOCKET, FD_LOG, FD_PROC_FILE, FD_PROC_DIRECTORY,
    FD_ANONYMOUS
};
struct fd_info {
    enum fd_type type;
    unsigned slot, size;
    int64_t modified;
    uint32_t nanoseconds, uid, gid;
    unsigned mode;
    bool executable;
    uint64_t proc_node;
};

void fd_init_stdio(struct fd_table *table, bool console_input);
/* The caller supplies an empty destination. A source number of -1 closes
   the corresponding child descriptor, as does a closed source at that index. */
bool fd_inherit(struct fd_table *dest, const struct fd_table *source, const int stdio[3]);
void fd_clone(struct fd_table *dest, const struct fd_table *source);
void fd_close_on_exec(struct fd_table *table);
void fd_close_all(struct fd_table *table);
struct path;
long fd_open_file(struct fd_table *table, const struct path *path, unsigned flags);
long fd_open_file_mode(struct fd_table *table, const struct path *path, unsigned flags,
                       unsigned mode, uint32_t uid, uint32_t gid);
long fd_open_directory(struct fd_table *table, unsigned slot, unsigned flags);
long fd_open_proc(struct fd_table *table, uint64_t node, bool directory, unsigned flags);
long fd_read(struct fd_table *table, int fd, void *buffer, size_t count, bool console_input);
long fd_pread(struct fd_table *table, int fd, void *buffer, size_t count, uint64_t offset);
long fd_pwrite(struct fd_table *table, int fd, const void *buffer, size_t count, uint64_t offset);
long fd_truncate(struct fd_table *table, int fd, uint64_t size);
long fd_sync(const struct fd_table *table, int fd);
long fd_record_lock(const struct fd_table *table, int fd, struct fd_lock_range *range, bool query);
long fd_linux_flock(const struct fd_table *table, int fd, unsigned operation);
bool fd_linux_flock_ready(const struct fd_table *table, int fd, unsigned operation);
/* Operations that require a store-backed file (for example mmap). */
long fd_file_pread(struct fd_table *table, int fd, void *buffer, size_t count, uint64_t offset);
bool fd_is_tcp_stream(const struct fd_table *table, int fd);
bool fd_can_write(const struct fd_table *table, int fd);
long fd_write(struct fd_table *table, int fd, const void *buffer, size_t count);
long fd_close(struct fd_table *table, int fd);
long fd_pipe(struct fd_table *table, int out[2]);
long fd_pty(struct fd_table *table, int out[2], unsigned rows, unsigned columns);
long fd_open_pty_master(struct fd_table *table, unsigned flags);
long fd_open_pty_slave(struct fd_table *table, struct pty *terminal, unsigned flags);
struct pty *fd_pty_end(const struct fd_table *table, int fd, bool master);
long fd_dup(struct fd_table *table, int fd, int start);
long fd_dup_to(struct fd_table *table, int fd, int dest);
long fd_get_info(const struct fd_table *table, int fd, struct fd_info *info);
long fd_get_flags(const struct fd_table *table, int fd);
long fd_set_flags(struct fd_table *table, int fd, unsigned flags);
long fd_seek(struct fd_table *table, int fd, int64_t offset, unsigned whence);
long fd_service_log_open(struct fd_table *table, unsigned index);
size_t fd_service_log_read(unsigned index, char *buffer);
void fd_service_log_clear(unsigned index);
bool fd_ready(struct fd_table *table, int fd, bool writing, bool console_input);
unsigned fd_linux_poll(struct fd_table *table, int fd, unsigned events, bool console_input);
long fd_linux_eventfd(struct fd_table *table, uint32_t initial, unsigned flags);
struct linux_epoll_event { uint32_t events, padding; uint64_t data; };
_Static_assert(sizeof(struct linux_epoll_event) == 16, "ARM64 Linux epoll_event ABI");
void fd_linux_epoll_refresh(void);
long fd_linux_epoll_create(struct fd_table *table, unsigned flags);
long fd_linux_epoll_ctl(struct fd_table *table, int epfd, int operation, int fd, uintptr_t event);
bool fd_linux_epoll_ready(const struct fd_table *table, int epfd);
long fd_linux_epoll_collect(struct fd_table *table, int epfd, uintptr_t output, int maximum);
long fd_linux_socket_result(long result, bool nonblocking);
/* Ancillary descriptors accompany bytes on a local stream. */
enum { FD_RIGHTS_MAX = 16, FD_LOCAL_TRANSFER_MAX = 4096 };
struct fd_rights {
    int fd[FD_RIGHTS_MAX];
    unsigned count, capacity;
    bool cloexec, truncated;
};
bool fd_is_local_stream(const struct fd_table *table, int fd);
long fd_linux_local_message(struct fd_table *table, int fd, bool send, void *bytes, size_t count,
                            unsigned flags, struct fd_rights *rights);
long fd_linux_socket_syscall(struct fd_table *table, unsigned cwd, unsigned umask,
                           unsigned long call, const uint64_t args[6]);
bool fd_linux_socket_ready(const struct fd_table *table, unsigned long call, int fd);
long fd_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                uintptr_t a2, bool console_input);
long fd_socket_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                       uintptr_t a2, uintptr_t a3, uint64_t *send_deadline);
bool fd_listens_on(const struct fd_table *table, unsigned port);
bool fd_has_dhcp_client(const struct fd_table *table);
bool fd_socket_ready(const struct fd_table *table, int fd, unsigned long call);

#endif
