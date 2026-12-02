#ifndef SOLIN_KERNEL_FD_H
#define SOLIN_KERNEL_FD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SOLIN_FD_MAX = 16, SOLIN_FD_BLOCKED = -1000 };

struct fd_description;
struct fd_table { struct fd_description *entries[SOLIN_FD_MAX]; };

void fd_init_stdio(struct fd_table *table, bool console_input);
/* The caller supplies an empty destination. A source number of -1 closes
   the corresponding child descriptor, as does a closed source at that index. */
bool fd_inherit(struct fd_table *dest, const struct fd_table *source, const int stdio[3]);
void fd_close_all(struct fd_table *table);
long fd_read(struct fd_table *table, int fd, void *buffer, size_t count, bool console_input);
bool fd_can_write(const struct fd_table *table, int fd);
long fd_write(struct fd_table *table, int fd, const void *buffer, size_t count);
long fd_close(struct fd_table *table, int fd);
long fd_pipe(struct fd_table *table, int out[2]);
long fd_service_log_open(struct fd_table *table, unsigned index);
size_t fd_service_log_read(unsigned index, char *buffer);
void fd_service_log_clear(unsigned index);
bool fd_ready(struct fd_table *table, int fd, bool writing, bool console_input);
long fd_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                uintptr_t a2, bool console_input);
long fd_socket_syscall(struct fd_table *table, unsigned long call, uintptr_t a0, uintptr_t a1,
                       uintptr_t a2, uintptr_t a3, uint64_t *send_deadline);
bool fd_listens_on(const struct fd_table *table, unsigned port);
bool fd_has_dhcp_client(const struct fd_table *table);
bool fd_socket_ready(const struct fd_table *table, int fd, unsigned long call);

#endif
