#ifndef SOLIN_USER_API_H
#define SOLIN_USER_API_H

#include "user_abi.h"
#include "gui_abi.h"

long pty_open(int pair[2], unsigned rows, unsigned columns);
long pty_resize(int master, unsigned rows, unsigned columns);
long pty_read(int master, void *buffer, unsigned long size, unsigned wait_ms);

long gpu_stream(unsigned op, void *data, unsigned count);
long display_size(struct solin_display_size *out);
/* Present a rectangle of XRGB8888 pixels. The source stride is in pixels. */
long display_present(unsigned x, unsigned y, unsigned width, unsigned height,
                     const unsigned *pixels, unsigned stride);
/* Stage contiguous full-width bands inside a repaint and publish them together.
   The rectangle is used only with SOLIN_DISPLAY_FRAME_BEGIN. */
long display_frame(unsigned operation, unsigned x, unsigned y, unsigned width, unsigned height);
/* Wait for a keyboard or pointer event. Returns 1 on success. */
long gui_event_read(solin_gui_event_t *event);

long console_write(const char *text, unsigned long length);
/* Foreground input returns available bytes, blocking until at least one arrives. */
long console_read(char *buf, unsigned long cap);
long process_list(void);
/* Exit with status 124 at the deadline, including during blocked I/O. Zero cancels. */
long process_alarm(unsigned milliseconds);
long process_delay(unsigned milliseconds);
long process_service_listens(unsigned long root_pid, unsigned port, unsigned wait_for_listener);
void *user_alloc(unsigned long bytes);
/* Reserve the desktop's optional native backing arena until exit. */
void *user_alloc_arena(unsigned long bytes);

/* Spawn copies argv and the three selected standard descriptors into the child.
   A successful wait consumes the exit status of one child. */
long process_spawn(const char *path, unsigned argc, const char *const argv[],
                   const struct solin_spawn_options *options);
long process_wait(unsigned long pid, int *status, unsigned flags);
long process_kill(unsigned long pid);
long process_foreground(unsigned long group);
long process_info(unsigned index, struct solin_process_info *info);
long chdir(const char *path);
long getcwd(char *buf, unsigned long capacity);
long file_mkdir(const char *path);
long file_remove(const char *path);
/* Atomically copy a file, symlink, or directory tree to a new name. */
long file_copy(const char *from, const char *to);
/* Rename replaces the exact destination atomically. Check returns the count
   of allocated filesystem blocks, or a negative error on inconsistency. */
long file_rename(const char *from, const char *to);
/* Replace a file whose content matches expected (up to SOLIN_FILE_COMPARE_LIMIT),
   retaining its mode and owner and using the replacement's modification time.
   A null expected pointer requires an absent target and performs an ordinary rename. */
long file_rename_if(const char *from, const char *to, const void *expected, unsigned long size);
/* Publish a data file atomically, rejecting destinations within the service data root. */
long service_archive_write(const char *destination, const void *data, unsigned long size,
                           const char *data_root);
long file_check(void);
long file_touch(const char *path);
long system_uptime(void);
unsigned long system_uptime_ms(void);
long system_memory(struct solin_memory_info *info);
long system_poweroff(void);
long system_reboot(void);
long kernel_install(const char *path);
long release_install(const char *kernel, const char *tools);
long shell_ready(void);
long solin_service_call(const struct solin_service_request *request, struct solin_service_result *result);
long solin_service_control(unsigned action, unsigned long a0, unsigned long a1, unsigned long a2);
/* Package mutations publish owned files and installed records in one checkpoint. */
long package_install(const struct solin_pkg_info *info, const void *elf, unsigned long size);
long package_remove(const struct solin_pkg_info *info);
/* On SOLIN_FILE_DEPENDENCY, these calls fill the optional blocked record. */
long package_install_batch(const struct solin_pkg_install *plans, unsigned long count,
                           struct solin_pkg_info *blocked);
long package_remove_checked(const struct solin_pkg_info *info, struct solin_pkg_info *blocked);
long package_restore_install(const struct solin_pkg_install *plans, unsigned long count,
                             struct solin_pkg_info *blocked, const struct solin_restore_spec *spec);
long package_trial_install(const struct solin_pkg_install *plans, unsigned long count,
                            struct solin_pkg_info *blocked, const char *executable);
long package_trial_finish(unsigned confirm);
/* Returns the number of records copied or a negative file error. */
long package_list(struct solin_pkg_info *records, unsigned long capacity);
/* Return the executable's owning package, followed by its exact dependency closure. */
long package_service_closure(const char *executable, struct solin_pkg_info *records,
                             unsigned long capacity);

long netdev_get_stats(struct solin_netdev_stats *stats);
long ether_hello_send(void);
long ether_hello_receive(char *message, unsigned long capacity);
long solin_ipv4_configure(unsigned address, unsigned mask, unsigned gateway);
long solin_ipv4_status(struct solin_ipv4_config *config);
long solin_ipv4_ping(unsigned destination, unsigned timeout_ms);

long socket(unsigned domain, unsigned type, unsigned protocol);
long bind(int fd, const struct solin_sockaddr_in *address);
long sendto(int fd, const void *buf, unsigned long bytes, const struct solin_sockaddr_in *address);
long recvfrom(int fd, void *buf, unsigned long capacity, struct solin_sockaddr_in *address);
/* A zero timeout polls once. An empty bound socket returns SOLIN_NET_TIMED_OUT. */
long recvfrom_timeout(int fd, void *buf, unsigned long capacity,
                      struct solin_sockaddr_in *address, unsigned timeout_ms);
long dhcp_client_pid(void);
long listen(int fd, int backlog);
/* Accept blocks until a connection is ready. The peer address is optional. */
long accept(int fd, struct solin_sockaddr_in *peer);
long connect(int fd, const struct solin_sockaddr_in *peer);

long fd_open(const char *path, unsigned long flags);
long fd_read(int fd, void *buffer, unsigned long size);
long fd_write(int fd, const void *buffer, unsigned long size);
long fd_close(int fd);
long fd_pipe(int ends[2]);
long fd_isatty(int fd);
long fd_size(int fd);
/* Read, write, and accept return SOLIN_FD_WOULD_BLOCK instead of waiting. */
long fd_nonblock(int fd, unsigned enabled);
/* Wait for any selected descriptor or the timeout. Each bit selects an fd. */
long fd_wait(unsigned read_mask, unsigned write_mask, unsigned milliseconds);

/* File calls return byte counts, or a negative solin_file_error. Reads return
   the entire file without a terminator. Writes take data (0) or an ELF (1). */
long file_read(const char *path, void *buf, unsigned long cap);
long file_write(const char *path, const void *buf, unsigned long size, unsigned long flags);
/* Directory entries are NUL-terminated. Both indexed calls return 0 at end. */
long dir_entry(const char *path, unsigned index, char *buf, unsigned cap);
/* Query the named entry with SOLIN_FILE_SELF, or a numbered directory child.
   Returns 1 and fills info on success. */
long file_stat(const char *path, struct solin_file_info *info, unsigned index);
long file_stat_long_raw(const char *path, struct solin_file_info_long *info, unsigned index);

static inline long file_stat_long(const char *path, struct solin_file_info_long *info, unsigned index)
{
    long result = file_stat_long_raw(path, info, index);
    if (result != SOLIN_FILE_INVALID)
        return result;
    /* A customized older kernel may boot alongside refreshed stock tools. */
    struct solin_file_info legacy;
    result = file_stat(path, &legacy, index);
    if (result == 1) {
        info->size = legacy.size;
        info->modified = legacy.modified;
        info->kind = legacy.kind;
        for (unsigned i = 0; i < SOLIN_NAME_MAX; ++i)
            info->name[i] = legacy.name[i];
    }
    return result;
}

static inline void print(const char *text)
{
    const char *end = text;
    while (*end)
        ++end;
    while (text < end) {
        long n = console_write(text, end - text);
        if (n <= 0)
            return;
        text += n;
    }
}

static inline const char *file_error_text(long error)
{
    switch (error) {
    case SOLIN_FILE_MISSING: return "File not found.\n";
    case SOLIN_FILE_PARENT_MISSING: return "Directory not found.\n";
    case SOLIN_FILE_NOT_DIRECTORY: return "Not a directory.\n";
    case SOLIN_FILE_IS_DIRECTORY: return "Is a directory.\n";
    case SOLIN_FILE_NAME_TOO_LONG: return "Path or file name is too long.\n";
    case SOLIN_FILE_BUFFER_SMALL: return "File or directory entry exceeds the buffer size.\n";
    case SOLIN_FILE_IO: return "I/O failed. Check the disk.\n";
    case SOLIN_FILE_FULL: return "Storage is full.\n";
    case SOLIN_FILE_BAD_EXECUTABLE: return "Unsupported Solin executable.\n";
    case SOLIN_FILE_EXISTS: return "File exists.\n";
    case SOLIN_FILE_NOT_EMPTY: return "Directory is not empty.\n";
    case SOLIN_FILE_BUSY: return "Directory is in use.\n";
    case SOLIN_FILE_DIRECTORY_ALIAS: return "Use the directory's own name to remove it.\n";
    case SOLIN_FILE_CHANGED: return "The destination changed.\n";
    case SOLIN_FD_BAD_FD: return "Bad file descriptor.\n";
    case SOLIN_FD_TABLE_FULL: return "Too many open files.\n";
    case SOLIN_FD_BROKEN_PIPE: return "Broken pipe.\n";
    default: return "Invalid path or buffer.\n";
    }
}

static inline void print_file_error(long error)
{
    const char *message = file_error_text(error);
    const char *end = message;
    while (*end)
        ++end;
    fd_write(2, message, end - message);
}

#endif
