#ifndef SOLIN_PROCFS_H
#define SOLIN_PROCFS_H

#include "store.h"
#include "solin.h"
#include <stddef.h>

typedef uint64_t procfs_node;
enum {
    PROCFS_ROOT = 1, DEVFS_ROOT = 240, DEVFS_NULL, DEVFS_URANDOM, DEVFS_TTY,
    DEVFS_PTMX, DEVFS_PTS,
    PROCFS_INODE_BASE = FILE_COUNT + 2,
    PROCFS_CLOCK_TICKS = 100, PROCFS_LOAD_SCALE = 2048,
};
enum procfs_type { PROCFS_FILE, PROCFS_DIRECTORY, PROCFS_SYMLINK, DEVFS_CHARACTER };

long procfs_type(procfs_node node, enum procfs_type *type);
long procfs_lookup(procfs_node dir, const char *name, bool follow, procfs_node *node);
long procfs_read(procfs_node node, void *buffer, size_t count, uint64_t offset);
long procfs_readdir(procfs_node dir, uint64_t index, char name[NAME_SIZE], procfs_node *node);
long procfs_readlink(procfs_node node, char *buffer, size_t count);
void procfs_owner(procfs_node node, uint32_t *uid, uint32_t *gid);
struct pty;
struct pty *procfs_pts_terminal(procfs_node node);
procfs_node procfs_pts_node(const struct pty *terminal);
bool procfs_is_character(procfs_node node);
long procfs_store_path(unsigned slot, char *buffer, size_t count);

struct procfs_process_info {
    uint64_t parent, group, session, foreground_group, started_ms, user_ticks, system_ticks;
    uint64_t voluntary_switches, involuntary_switches;
    unsigned cwd, executable, virtual_pages, resident_pages, text_pages, data_pages, tty_device;
    uint32_t uid[3], gid[3];
    char name[NAME_SIZE], state;
    bool terminal;
};

struct procfs_cpu_info {
    uint64_t user_ticks, system_ticks, idle_ticks;
};

struct procfs_system_info {
    uint64_t elapsed_ticks, boot_time, last_pid, load[3];
    struct procfs_cpu_info cpu[SOLIN_CPU_MAX];
    unsigned cpu_count;
    unsigned runnable, processes;
};

bool procfs_process_get(uint64_t pid, struct procfs_process_info *info);
void procfs_process_owner(uint64_t pid, uint32_t *uid, uint32_t *gid);
bool procfs_process_can_inspect(uint64_t pid);
uint64_t procfs_process_pid(unsigned slot);
size_t procfs_process_cmdline(uint64_t pid, void *buffer, size_t count, uint64_t offset);
long procfs_process_fd_path(uint64_t pid, unsigned fd, char *buffer, size_t count);
size_t procfs_unused_process_kib(void);
void procfs_system_get(struct procfs_system_info *info);

#endif
