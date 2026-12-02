#ifndef SOLIN_KERNEL_FD_H
#define SOLIN_KERNEL_FD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SOLIN_FD_MAX = 16, SOLIN_FD_BLOCKED = -1000 };
enum { FD_NOT_SEEKABLE = -1002, FD_NONBLOCK = 32 };

struct fd_description;
struct fd_table {
    struct fd_description *entries[SOLIN_FD_MAX];
    bool close_on_exec[SOLIN_FD_MAX];
};
enum fd_type {
    FD_FILE, FD_DIRECTORY, FD_TERMINAL, FD_PIPE, FD_SOCKET, FD_LOG, FD_PROC_FILE, FD_PROC_DIRECTORY
};
struct fd_info {
    enum fd_type type;
    unsigned slot, size;
    uint32_t modified;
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
long fd_open_directory(struct fd_table *table, unsigned slot, unsigned flags);
long fd_open_proc(struct fd_table *table, uint64_t node, bool directory, unsigned flags);
long fd_read(struct fd_table *table, int fd, void *buffer, size_t count, bool console_input);
long fd_pread(struct fd_table *table, int fd, void *buffer, size_t count, uint64_t offset);
/* Operations that require a store-backed file (for example mmap). */
long fd_file_pread(struct fd_table *table, int fd, void *buffer, size_t count, uint64_t offset);
bool fd_can_write(const struct fd_table *table, int fd);
long fd_write(struct fd_table *table, int fd, const void *buffer, size_t count);
long fd_close(struct fd_table *table, int fd);
long fd_pipe(struct fd_table *table, int out[2]);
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
long fd_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                uintptr_t a2, bool console_input);
long fd_socket_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                       uintptr_t a2, uintptr_t a3, uint64_t *send_deadline);
bool fd_listens_on(const struct fd_table *table, unsigned port);
bool fd_has_dhcp_client(const struct fd_table *table);
bool fd_socket_ready(const struct fd_table *table, int fd, unsigned long call);

#endif
