#ifndef SOLIN_GUEST_STREAM_H
#define SOLIN_GUEST_STREAM_H

long fd_open(const char *path, unsigned long flags);
long fd_read(int fd, void *buffer, unsigned long size);
long fd_write(int fd, const void *buffer, unsigned long size);
long fd_close(int fd);
long fd_isatty(int fd);
void *user_alloc(unsigned long bytes);

long write_all(int fd, const char *buffer, long bytes);
void print_file_error(long error);

enum { SOLIN_FD_RDONLY = 0, STREAM_BUFFER_SIZE = 4096 };

#endif
