#include "linux_files.h"
#include "fd.h"
#include "fd_abi.h"
#include "file_syscalls.h"
#include "kernel_boot.h"
#include "linux_abi.h"
#include "procfs.h"
#include "pty.h"
#include "solin.h"
#include "store.h"
#include "user_abi.h"
#include <string.h>

enum {
    AT_FDCWD = -100,
    AT_SYMLINK_NOFOLLOW = 0x100,
    AT_EACCESS = 0x200,
    AT_REMOVEDIR = 0x200,
    AT_NO_AUTOMOUNT = 0x800,
    AT_EMPTY_PATH = 0x1000,
};

enum {
    O_ACCMODE = 3,
    O_WRONLY = 1,
    O_RDWR = 2,
    O_CREAT = 0100,
    O_EXCL = 0200,
    O_NOCTTY = 0400,
    O_TRUNC = 01000,
    O_APPEND = 02000,
    O_NONBLOCK = 04000,
    O_DIRECTORY = 040000,
    O_NOFOLLOW = 0100000,
    O_LARGEFILE = 0400000,
    O_CLOEXEC = 02000000,
    O_PATH = 010000000,
};

enum {
    F_DUPFD = 0,
    F_GETFD = 1,
    F_SETFD = 2,
    F_GETFL = 3,
    F_SETFL = 4,
    F_GETLK = 5,
    F_SETLK = 6,
    F_DUPFD_CLOEXEC = 1030,
    FD_CLOEXEC = 1,
};

enum {
    MODE_FIFO = 0010000,
    MODE_CHAR = 0020000,
    MODE_DIR = 0040000,
    MODE_REG = 0100000,
    MODE_SYMLINK = 0120000,
    MODE_SOCKET = 0140000,
    DT_CHAR = 2,
    DT_DIR = 4,
    DT_REG = 8,
    DT_SYMLINK = 10,
    DT_SOCK = 12,
};

/* AArch64's kernel stat and linux_dirent64 wire layouts. */
struct linux_stat {
    uint64_t dev, ino;
    uint32_t mode, nlink, uid, gid;
    uint64_t rdev, pad1;
    int64_t size;
    int32_t blksize, pad2;
    int64_t blocks, atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
    uint32_t unused[2];
};

struct linux_dirent {
    uint64_t ino;
    int64_t off;
    uint16_t reclen;
    uint8_t type;
    char name[NAME_SIZE];
};

struct linux_iovec {
    uintptr_t base;
    size_t size;
};

struct linux_flock {
    int16_t type, whence;
    int64_t start, length;
    int32_t pid;
};

struct linux_path {
    struct path disk;
    procfs_node proc;
    enum procfs_type type;
};

enum { UTIME_NOW = 1073741823, UTIME_OMIT = 1073741822 };
struct linux_timespec { int64_t seconds, nanoseconds; };

/* Import the full vector before a readv buffer can overwrite part of it. */
static struct linux_iovec vectors[1024];

_Static_assert(sizeof(struct linux_stat) == 128 && offsetof(struct linux_stat, size) == 48,
               "AArch64 stat layout");
_Static_assert(offsetof(struct linux_dirent, name) == 19, "Linux getdents64 layout");
_Static_assert(sizeof(struct linux_flock) == 32 && offsetof(struct linux_flock, pid) == 24,
               "AArch64 flock layout");

long linux_file_result(long result)
{
    if (result >= 0 || result == SOLIN_FD_BLOCKED)
        return result;
    switch (result) {
    case SOLIN_FILE_MISSING:
    case SOLIN_FILE_PARENT_MISSING: return -LINUX_ENOENT;
    case SOLIN_FILE_NOT_DIRECTORY: return -LINUX_ENOTDIR;
    case SOLIN_FILE_IS_DIRECTORY: return -LINUX_EISDIR;
    case SOLIN_FILE_NAME_TOO_LONG: return -LINUX_ENAMETOOLONG;
    case SOLIN_FILE_EXISTS: return -LINUX_EEXIST;
    case SOLIN_FILE_NOT_EMPTY: return -LINUX_ENOTEMPTY;
    case SOLIN_FILE_ROOT: return -LINUX_EBUSY;
    case SOLIN_FILE_DIRECTORY_ALIAS: return -LINUX_EINVAL;
    case SOLIN_FILE_BUSY: return -LINUX_EBUSY;
    case SOLIN_FILE_INVALID: return -LINUX_EINVAL;
    case SOLIN_FILE_FULL: return -LINUX_ENOSPC;
    case SOLIN_FD_BAD_FD: return -LINUX_EBADF;
    case SOLIN_FD_TABLE_FULL: return -LINUX_EMFILE;
    case SOLIN_FD_BROKEN_PIPE: return -LINUX_EPIPE;
    case FD_NOT_SEEKABLE: return -LINUX_ESPIPE;
    case FD_NOT_CONNECTED: return -LINUX_ENOTCONN;
    case FD_PTY_IO_ERROR: return -LINUX_EIO;
    case FD_PTY_FULL: return -LINUX_ENOSPC;
    case FD_LOCK_CONFLICT: return -LINUX_EAGAIN;
    case FD_LOCK_FULL: return -LINUX_ENOLCK;
    case FD_LOCK_OVERFLOW: return -LINUX_EOVERFLOW;
    default: return -LINUX_EIO;
    }
}

static long linux_get_name(uintptr_t address, char name[SOLIN_PATH_MAX])
{
    for (unsigned i = 0; i < SOLIN_PATH_MAX; ++i) {
        if (!user_range(address + i, 1, false))
            return -LINUX_EFAULT;
        name[i] = *(const char *)(address + i);
        if (!name[i])
            return i;
    }
    return -LINUX_ENAMETOOLONG;
}

bool linux_store_access(unsigned slot, unsigned mask, bool effective)
{
    struct store_metadata metadata = store_metadata(slot);
    return process_mode_access(store_permissions(slot, metadata), metadata.uid, metadata.gid,
                               mask, effective);
}

static uint32_t creation_group(unsigned parent)
{
    struct store_metadata metadata = store_metadata(parent);
    return store_permissions(parent, metadata) & 02000 ? metadata.gid : process_group_id(true);
}

long linux_mutation_access(const struct path *path)
{
    if (!linux_store_access(path->parent, 3, true))
        return -LINUX_EACCES;
    uint32_t uid = process_user_id(true);
    if (uid && path->slot != NO_SLOT) {
        struct store_metadata parent = store_metadata(path->parent);
        if ((store_permissions(path->parent, parent) & 01000) && uid != parent.uid &&
            uid != store_metadata(path->slot).uid)
            return -LINUX_EPERM;
    }
    return 0;
}

static bool search_directory(unsigned slot, bool effective)
{
    return linux_store_access(slot, 1, effective);
}

static long linux_disk_lookup(unsigned cwd, const char *name, bool directory_suffix,
                              bool follow, bool effective, struct path *path, const char **suffix)
{
    const char *error = store_walk_at_checked(cwd, name, directory_suffix, follow, path, suffix,
        process_user_id(effective) ? search_directory : NULL, effective);
    if (!error)
        return 0;
    if (!strcmp(error, STORE_SEARCH_DENIED))
        return -LINUX_EACCES;
    if (!strcmp(error, "Not a directory."))
        return -LINUX_ENOTDIR;
    if (!strcmp(error, STORE_NAME_TOO_LONG))
        return -LINUX_ENAMETOOLONG;
    return -LINUX_ENOENT;
}

static const char *virtual_mount(unsigned cwd, const char *name, bool effective, procfs_node *root)
{
    /* Both virtual mounts live at the disk root, including through aliases. */
    const char *component = name;
    while (*component) {
        while (*component == '/')
            ++component;
        const char *end = component;
        while (*end && *end != '/')
            ++end;
        *root = 0;
        if (end - component == 4 && component[0] == 'p' && component[1] == 'r' &&
            component[2] == 'o' && component[3] == 'c')
            *root = PROCFS_ROOT;
        if (end - component == 3 && component[0] == 'd' && component[1] == 'e' && component[2] == 'v')
            *root = DEVFS_ROOT;
        if (*root) {
            if (component == name) {
                if (cwd == ROOT_SLOT)
                    return end;
            } else {
                char prefix[SOLIN_PATH_MAX];
                size_t length = component - name;
                memcpy(prefix, name, length);
                prefix[length] = 0;
                struct path path;
                const char *suffix;
                if (!linux_disk_lookup(cwd, prefix, false, false, effective, &path, &suffix) &&
                    !suffix && path.slot == ROOT_SLOT)
                    return end;
            }
        }
        component = end;
    }
    return NULL;
}

static long linux_lookup_path(unsigned cwd, procfs_node node, const char *name,
                              bool follow, bool directory_suffix, bool effective,
                              struct linux_path *path)
{
    if (*name == '/')
        node = 0;
    bool follow_node = false;
    unsigned links = 0, proc_links = 0;
    char link_path[SOLIN_PATH_MAX];
    for (;;) {
        if (!node) {
            path->proc = 0;
            if (!*name)
                name = "/";
            procfs_node root;
            const char *mount = virtual_mount(cwd, name, effective, &root);
            if (!mount) {
                const char *suffix;
                long result = linux_disk_lookup(cwd, name, directory_suffix, follow, effective,
                                                &path->disk, &suffix);
                if (result < 0 || !suffix)
                    return result;
                if (links++ == 40)
                    return -LINUX_ELOOP;
                char target[SOLIN_PATH_MAX];
                result = store_readlink(path->disk.slot, target, sizeof(target));
                if (result <= 0)
                    return -LINUX_EIO;
                size_t tail = strlen(suffix) + 1;
                if ((size_t)result + tail > sizeof(target))
                    return -LINUX_ENAMETOOLONG;
                memcpy(target + result, suffix, tail);
                memcpy(link_path, target, result + tail);
                name = link_path;
                cwd = path->disk.parent;
                continue;
            }
            node = root;
            name = mount;
        }
        path->proc = node;
        long result = procfs_type(node, &path->type);
        if (result < 0)
            return linux_file_result(result);
        if (path->type == PROCFS_SYMLINK && follow_node) {
            if (links++ == 40 || proc_links++ == 8)
                return -LINUX_ELOOP;
            char target[SOLIN_PATH_MAX];
            result = procfs_readlink(node, target, sizeof(target));
            if (result < 0)
                return linux_file_result(result);
            size_t suffix = strlen(name) + 1;
            if ((size_t)result + suffix > sizeof(target))
                return -LINUX_ENAMETOOLONG;
            memcpy(target + result, name, suffix);
            if (target[0] != '/')
                return -LINUX_ENOENT;
            memcpy(link_path, target, result + suffix);
            name = link_path;
            node = 0;
            cwd = ROOT_SLOT;
            continue;
        }
        if (!*name)
            return 0;
        if (path->type != PROCFS_DIRECTORY)
            return -LINUX_ENOTDIR;
        while (*name == '/')
            ++name;
        if (!*name)
            return 0;

        char component[NAME_SIZE];
        size_t length = 0;
        while (*name && *name != '/') {
            if (length == sizeof(component) - 1)
                return -LINUX_ENAMETOOLONG;
            component[length++] = *name++;
        }
        component[length] = 0;
        if ((node == PROCFS_ROOT || node == DEVFS_ROOT) && !strcmp(component, "..")) {
            node = 0;
            cwd = ROOT_SLOT;
            continue;
        }
        follow_node = follow || *name == '/';
        result = procfs_lookup(node, component, follow_node, &node);
        if (result < 0)
            return linux_file_result(result);
    }
}

static long linux_lookup(struct fd_table *table, unsigned cwd, int dirfd, const char *name,
                         bool follow, bool directory_suffix, bool effective,
                         struct linux_path *path)
{
    *path = (struct linux_path){0};
    if (!name[0])
        return -LINUX_ENOENT;
    procfs_node node = 0;
    if (name[0] != '/' && dirfd != AT_FDCWD) {
        struct fd_info info;
        long result = fd_get_info(table, dirfd, &info);
        if (result < 0)
            return linux_file_result(result);
        if (info.type == FD_PROC_DIRECTORY)
            node = info.proc_node;
        else if (info.type != FD_DIRECTORY)
            return -LINUX_ENOTDIR;
        else if (!store_directory(info.slot))
            return -LINUX_ENOENT;
        else
            cwd = info.slot;
    }
    return linux_lookup_path(cwd, node, name, follow, directory_suffix, effective, path);
}

static long linux_existing_path(struct fd_table *table, unsigned cwd, int dirfd,
                                uintptr_t address, bool follow, struct linux_path *path)
{
    char name[SOLIN_PATH_MAX];
    long result = linux_get_name(address, name);
    if (result >= 0)
        result = linux_lookup(table, cwd, dirfd, name, follow, false, true, path);
    return result < 0 ? result : !path->proc && path->disk.slot == NO_SLOT ? -LINUX_ENOENT : 0;
}

long linux_executable_name(unsigned cwd, const char *name, struct path *disk)
{
    struct linux_path path = {0};
    if (!*name)
        return -LINUX_ENOENT;
    long result = linux_lookup_path(cwd, 0, name, true, false, true, &path);
    if (result < 0)
        return result;
    if (!path.proc && path.disk.slot == NO_SLOT)
        return -LINUX_ENOENT;
    if (path.proc || (store_explicit_mode(path.disk.slot) && !store_executable(path.disk.slot)) ||
        !linux_store_access(path.disk.slot, 1, true))
        return -LINUX_EACCES;
    *disk = path.disk;
    return 0;
}

long linux_executable_path(unsigned cwd, uintptr_t address, struct path *disk)
{
    char name[SOLIN_PATH_MAX];
    long result = linux_get_name(address, name);
    return result < 0 ? result : linux_executable_name(cwd, name, disk);
}

long linux_disk_path(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t address,
                     struct path *disk, bool directory_suffix)
{
    char name[SOLIN_PATH_MAX];
    long result = linux_get_name(address, name);
    if (result < 0)
        return result;
    bool trailing_slash = result > 1 && name[result - 1] == '/';
    if (trailing_slash)
        while (result > 1 && name[result - 1] == '/')
            name[--result] = 0;
    struct linux_path path;
    result = linux_lookup(table, cwd, dirfd, name, false, directory_suffix, true, &path);
    if (path.proc)
        return -LINUX_EROFS;
    if (!result && trailing_slash && !directory_suffix) {
        if (path.disk.slot == NO_SLOT)
            return -LINUX_ENOENT;
        if (!store_directory(path.disk.slot))
            return -LINUX_ENOTDIR;
    }
    if (!result)
        *disk = path.disk;
    return result;
}

static unsigned solin_status_flags(unsigned flags)
{
    if (flags & O_PATH)
        return FD_PATH_ONLY;
    return (flags & O_NONBLOCK ? FD_NONBLOCK : 0) |
           (flags & O_APPEND ? SOLIN_FD_APPEND : 0);
}

static long linux_openat(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t address,
                         unsigned flags, unsigned mode)
{
    const unsigned supported = O_ACCMODE | O_CREAT | O_EXCL | O_NOCTTY | O_TRUNC | O_APPEND |
        O_NONBLOCK | O_DIRECTORY | O_NOFOLLOW | O_LARGEFILE | O_CLOEXEC | O_PATH;
    if (flags & ~supported)
        return -LINUX_EINVAL;
    if (flags & O_PATH)
        flags &= O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    unsigned access = flags & O_ACCMODE;
    if (access == O_ACCMODE)
        return -LINUX_EINVAL;
    char name[SOLIN_PATH_MAX];
    struct linux_path path;
    long result = linux_get_name(address, name);
    if (result < 0)
        return result;
    bool exclusive = (flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL);
    result = linux_lookup(table, cwd, dirfd, name, !(flags & O_NOFOLLOW) && !exclusive, false, true,
                          &path);
    if (result < 0)
        return path.proc && result == -LINUX_ENOENT && (flags & O_CREAT) ? -LINUX_EROFS : result;
    if (exclusive && (path.proc || path.disk.slot != NO_SLOT))
        return -LINUX_EEXIST;
    if (path.proc) {
        bool directory = path.type == PROCFS_DIRECTORY;
        if (path.type == PROCFS_SYMLINK)
            return -LINUX_ELOOP;
        if ((flags & O_DIRECTORY) && !directory)
            return -LINUX_ENOTDIR;
        if ((flags & O_PATH) && !directory)
            return -LINUX_EOPNOTSUPP;
        if (path.type != DEVFS_CHARACTER && (access || (flags & (O_CREAT | O_TRUNC))))
            return directory ? -LINUX_EISDIR : -LINUX_EROFS;
        unsigned open_flags = solin_status_flags(flags) |
            (access == O_RDWR ? SOLIN_FD_RDWR : access == O_WRONLY ? SOLIN_FD_WRONLY : 0);
        struct pty *terminal = procfs_pts_terminal(path.proc);
        if (path.proc == DEVFS_TTY) {
            terminal = linux_controlling_pty();
            if (!terminal)
                return -LINUX_ENXIO;
        }
        if (terminal) {
            unsigned permissions;
            uint32_t uid, gid;
            pty_get_permissions(terminal, &permissions, &uid, &gid);
            unsigned mask = access == O_WRONLY ? 2 : access == O_RDWR ? 6 : 4;
            if (path.proc != DEVFS_TTY && !process_mode_access(permissions, uid, gid, mask, true))
                return -LINUX_EACCES;
            result = fd_open_pty_slave(table, terminal, open_flags);
            if (result >= 0 && !(flags & O_NOCTTY))
                linux_acquire_pty(terminal);
        } else if (path.proc == DEVFS_PTMX) {
            result = fd_open_pty_master(table, open_flags);
        } else {
            result = fd_open_proc(table, path.proc, directory, open_flags);
        }
    } else if (store_symlink(path.disk.slot)) {
        return -LINUX_ELOOP;
    } else if ((flags & O_DIRECTORY) && !store_directory(path.disk.slot)) {
        return path.disk.slot == NO_SLOT ? -LINUX_ENOENT : -LINUX_ENOTDIR;
    } else if (store_directory(path.disk.slot)) {
        if (access || (flags & (O_CREAT | O_TRUNC)))
            return -LINUX_EISDIR;
        if (!(flags & O_PATH) && !linux_store_access(path.disk.slot, 4, true))
            return -LINUX_EACCES;
        result = fd_open_directory(table, path.disk.slot, solin_status_flags(flags));
    } else if (store_socket(path.disk.slot)) {
        return -LINUX_ENXIO;
    } else {
        if (flags & O_PATH)
            return path.disk.slot == NO_SLOT ? -LINUX_ENOENT : -LINUX_EOPNOTSUPP;
        if ((access || (flags & (O_CREAT | O_TRUNC))) &&
            (kernel_boot_protected(&path.disk) || store_package_protected(&path.disk)))
            return -LINUX_EBUSY;
        if (path.disk.slot == NO_SLOT && (flags & O_CREAT)) {
            result = linux_mutation_access(&path.disk);
            if (result < 0)
                return result;
        } else if (path.disk.slot != NO_SLOT) {
            unsigned mask = access == O_WRONLY ? 2 : access == O_RDWR ? 6 : 4;
            if ((flags & O_TRUNC))
                mask |= 2;
            if (!linux_store_access(path.disk.slot, mask, true))
                return -LINUX_EACCES;
        }
        unsigned open_flags = solin_status_flags(flags) |
            (access == O_WRONLY ? SOLIN_FD_WRONLY : access == O_RDWR ? SOLIN_FD_RDWR : 0) |
            (flags & O_CREAT ? SOLIN_FD_CREAT : 0) | (flags & O_TRUNC ? SOLIN_FD_TRUNC : 0);
        uint32_t gid = creation_group(path.disk.parent);
        if (process_user_id(true) && !process_in_group(gid, true))
            mode &= ~02000u;
        result = fd_open_file_mode(table, &path.disk, open_flags, mode, process_user_id(true), gid);
    }
    if (result >= 0)
        table->close_on_exec[result] = (flags & O_CLOEXEC) != 0;
    return linux_file_result(result);
}

static long linux_record_lock(struct fd_table *table, int fd, uintptr_t address, bool query)
{
    struct linux_flock flock;
    if (!user_range(address, sizeof(flock), query))
        return -LINUX_EFAULT;
    memcpy(&flock, (const void *)address, sizeof(flock));
    if (flock.type < FD_LOCK_READ || flock.type > FD_LOCK_UNLOCK)
        return -LINUX_EINVAL;
    struct fd_lock_range range = {.type = flock.type, .whence = flock.whence,
        .start = flock.start, .length = flock.length};
    long result = fd_record_lock(table, fd, &range, query);
    if (!result && query) {
        flock.type = range.type;
        if (range.type != FD_LOCK_UNLOCK) {
            flock.whence = range.whence;
            flock.start = range.start;
            flock.length = range.length;
            flock.pid = range.pid;
        }
        memcpy((void *)address, &flock, sizeof(flock));
    }
    return linux_file_result(result);
}

static long linux_fcntl(struct fd_table *table, int fd, unsigned command, uintptr_t arg)
{
    long flags = fd_get_flags(table, fd);
    if (flags < 0)
        return linux_file_result(flags);
    if ((flags & FD_PATH_ONLY) && command != F_GETFD && command != F_SETFD &&
        command != F_GETFL && command != F_DUPFD && command != F_DUPFD_CLOEXEC)
        return -LINUX_EBADF;
    switch (command) {
    case F_DUPFD:
    case F_DUPFD_CLOEXEC: {
        if (arg >= SOLIN_FD_MAX)
            return -LINUX_EINVAL;
        long result = fd_dup(table, fd, arg);
        if (result >= 0)
            table->close_on_exec[result] = command == F_DUPFD_CLOEXEC;
        return linux_file_result(result);
    }
    case F_GETFD:
        return table->close_on_exec[fd] ? FD_CLOEXEC : 0;
    case F_SETFD:
        table->close_on_exec[fd] = (arg & FD_CLOEXEC) != 0;
        return 0;
    case F_GETFL: {
        if (flags & FD_PATH_ONLY)
            return O_PATH | O_DIRECTORY;
        struct fd_info info;
        fd_get_info(table, fd, &info);
        return (flags & SOLIN_FD_WRONLY ? O_WRONLY : flags & SOLIN_FD_RDWR ? O_RDWR : 0) |
               (flags & SOLIN_FD_APPEND ? O_APPEND : 0) | (flags & FD_NONBLOCK ? O_NONBLOCK : 0) |
               (info.type == FD_DIRECTORY || info.type == FD_PROC_DIRECTORY
                    ? O_DIRECTORY : O_LARGEFILE);
    }
    case F_SETFL:
        return linux_file_result(fd_set_flags(table, fd, solin_status_flags(arg)));
    case F_GETLK:
    case F_SETLK:
        return linux_record_lock(table, fd, arg, command == F_GETLK);
    default:
        return -LINUX_EINVAL;
    }
}

static long linux_pipe2(struct fd_table *table, uintptr_t address, unsigned flags)
{
    int pair[2];
    if (flags & ~(O_CLOEXEC | O_NONBLOCK))
        return -LINUX_EINVAL;
    if (!user_range(address, sizeof(pair), true))
        return -LINUX_EFAULT;
    long result = fd_pipe(table, pair);
    if (result < 0)
        return linux_file_result(result);
    for (unsigned i = 0; i < 2; ++i) {
        table->close_on_exec[pair[i]] = (flags & O_CLOEXEC) != 0;
        if (flags & O_NONBLOCK)
            fd_set_flags(table, pair[i], FD_NONBLOCK);
    }
    memcpy((void *)address, pair, sizeof(pair));
    return 0;
}

static uint64_t proc_inode(procfs_node node)
{
    return PROCFS_INODE_BASE + node;
}

static long linux_stat_proc(procfs_node node, enum procfs_type type, uintptr_t address)
{
    if (!user_range(address, sizeof(struct linux_stat), true))
        return -LINUX_EFAULT;
    static const unsigned modes[] = {
        [PROCFS_FILE] = MODE_REG | 0444,
        [PROCFS_DIRECTORY] = MODE_DIR | 0555,
        [PROCFS_SYMLINK] = MODE_SYMLINK | 0777, [DEVFS_CHARACTER] = MODE_CHAR | 0666,
    };
    struct linux_stat stat = {
        .dev = 2,
        .ino = proc_inode(node),
        .rdev = node == DEVFS_NULL ? 0x103 : node == DEVFS_URANDOM ? 0x109 :
                node == DEVFS_TTY ? 0x500 : node == DEVFS_PTMX ? 0x502 : 0,
        .mode = modes[type],
        .nlink = type == PROCFS_DIRECTORY ? 2 : 1,
        .blksize = SOLIN_PAGE_SIZE,
    };
    struct pty *terminal = procfs_pts_terminal(node);
    if (terminal) {
        unsigned mode;
        pty_get_permissions(terminal, &mode, &stat.uid, &stat.gid);
        stat.mode = MODE_CHAR | mode;
        stat.rdev = 0x8800 | pty_number(terminal);
    } else {
        procfs_owner(node, &stat.uid, &stat.gid);
    }
    memcpy((void *)address, &stat, sizeof(stat));
    return 0;
}

static long linux_stat_info(const struct fd_info *info, uintptr_t address)
{
    if (info->proc_node)
        return linux_stat_proc(info->proc_node,
                               info->type == FD_PROC_DIRECTORY ? PROCFS_DIRECTORY :
                               procfs_is_character(info->proc_node) ?
                               DEVFS_CHARACTER : PROCFS_FILE,
                               address);
    if (!user_range(address, sizeof(struct linux_stat), true))
        return -LINUX_EFAULT;
    static const unsigned modes[] = {
        [FD_FILE] = MODE_REG | 0644, [FD_DIRECTORY] = MODE_DIR | 0755,
        [FD_TERMINAL] = MODE_CHAR | 0666, [FD_PIPE] = MODE_FIFO | 0600,
        [FD_SOCKET] = MODE_SOCKET | 0600, [FD_LOG] = MODE_REG | 0600,
        [FD_ANONYMOUS] = 0600,
    };
    bool disk_file = info->type == FD_FILE || info->type == FD_DIRECTORY;
    struct linux_stat stat = {
        .dev = disk_file ? 1 : 0,
        .ino = disk_file ? info->slot + 1 : 0,
        .mode = modes[info->type] | (info->executable ? 0111 : 0),
        .nlink = 1,
        .uid = info->uid, .gid = info->gid,
        .rdev = info->type == FD_TERMINAL ? (5 << 8) | 1 : 0,
        .size = info->size,
        .blksize = SOLIN_PAGE_SIZE,
        .blocks = (info->size + 511u) / 512u,
        .atime = info->modified, .mtime = info->modified, .ctime = info->modified,
        .atime_nsec = info->nanoseconds, .mtime_nsec = info->nanoseconds,
        .ctime_nsec = info->nanoseconds,
    };
    if (disk_file && info->mode != STORE_DEFAULT_MODE)
        stat.mode = (stat.mode & 0170000u) | info->mode;
    if (disk_file && store_symlink(info->slot))
        stat.mode = MODE_SYMLINK | 0777;
    if (disk_file && store_socket(info->slot))
        stat.mode = MODE_SOCKET | info->mode;
    if (disk_file && info->slot < FILE_COUNT && !store_files()[info->slot].name[0])
        stat.nlink = 0;
    memcpy((void *)address, &stat, sizeof(stat));
    return 0;
}

static long linux_fstat(const struct fd_table *table, int fd, uintptr_t address)
{
    struct fd_info info;
    long result = fd_get_info(table, fd, &info);
    return result < 0 ? linux_file_result(result) : linux_stat_info(&info, address);
}

static long linux_fstatat(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                          uintptr_t address, unsigned flags)
{
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT | AT_EMPTY_PATH))
        return -LINUX_EINVAL;
    char path_name[SOLIN_PATH_MAX];
    long result = linux_get_name(name, path_name);
    if (result < 0)
        return result;
    unsigned slot;
    if (!result && (flags & AT_EMPTY_PATH)) {
        if (dirfd != AT_FDCWD)
            return linux_fstat(table, dirfd, address);
        slot = cwd;
    } else {
        struct linux_path path;
        result = linux_lookup(table, cwd, dirfd, path_name, !(flags & AT_SYMLINK_NOFOLLOW),
                              false, true, &path);
        if (result < 0)
            return result;
        if (path.proc)
            return linux_stat_proc(path.proc, path.type, address);
        slot = path.disk.slot;
    }
    if (slot == NO_SLOT)
        return -LINUX_ENOENT;
    struct store_metadata metadata = store_metadata(slot);
    const struct fd_info info = {
        .type = store_directory(slot) ? FD_DIRECTORY : FD_FILE,
        .slot = slot,
        .modified = metadata.modified,
        .nanoseconds = metadata.nanoseconds,
        .uid = metadata.uid, .gid = metadata.gid,
        .mode = metadata.mode,
        .size = store_file_size(slot),
        .executable = store_executable(slot),
    };
    return linux_stat_info(&info, address);
}

static size_t linux_copy_dirent(uintptr_t buffer, size_t capacity, const char *name,
                                uint64_t inode, unsigned type, uint64_t next)
{
    size_t length = strlen(name) + 1;
    size_t reclen = (offsetof(struct linux_dirent, name) + length + 7) & ~7ul;
    if (reclen > capacity)
        return 0;
    struct linux_dirent dirent;
    memset(&dirent, 0, sizeof(dirent));
    dirent.ino = inode;
    dirent.off = next;
    dirent.reclen = reclen;
    dirent.type = type;
    memcpy(dirent.name, name, length);
    memcpy((void *)buffer, &dirent, reclen);
    return reclen;
}

static long linux_proc_getdents(struct fd_table *table, int fd, procfs_node dir,
                                uintptr_t buffer, size_t count)
{
    uint64_t pos = fd_seek(table, fd, 0, 1);
    size_t used = 0;
    for (;;) {
        char name[NAME_SIZE];
        procfs_node node;
        long result = procfs_readdir(dir, pos, name, &node);
        if (result <= 0)
            return used ? (long)used : linux_file_result(result);
        bool root_parent = (dir == PROCFS_ROOT || dir == DEVFS_ROOT) && !strcmp(name, "..");
        enum procfs_type type = PROCFS_DIRECTORY;
        if (!root_parent) {
            result = procfs_type(node, &type);
            if (result < 0)
                return used ? (long)used : linux_file_result(result);
        }
        static const unsigned types[] = {
            [PROCFS_FILE] = DT_REG, [PROCFS_DIRECTORY] = DT_DIR, [PROCFS_SYMLINK] = DT_SYMLINK,
            [DEVFS_CHARACTER] = DT_CHAR,
        };
        uint64_t inode = root_parent ? ROOT_SLOT + 1 : proc_inode(node);
        size_t bytes = linux_copy_dirent(buffer + used, count - used, name, inode, types[type], pos + 1);
        if (!bytes)
            return used ? (long)used : -LINUX_EINVAL;
        used += bytes;
        fd_seek(table, fd, ++pos, 0);
    }
}

static long linux_disk_getdents(struct fd_table *table, int fd, unsigned directory,
                                uintptr_t buffer, size_t count)
{
    uint64_t pos = fd_seek(table, fd, 0, 1);
    size_t used = 0;
    uint64_t end = FILE_COUNT + 2u + (directory == ROOT_SLOT ? 2 : 0);
    const struct file *files = store_files();
    while (pos < end) {
        const char *name;
        uint64_t inode;
        unsigned type = DT_DIR;
        if (pos == 0) {
            name = ".";
            inode = directory + 1;
        } else if (pos == 1) {
            name = "..";
            inode = store_parent(directory) + 1;
        } else if (pos >= FILE_COUNT + 2u) {
            bool proc = pos == FILE_COUNT + 2u;
            name = proc ? "proc" : "dev";
            inode = proc_inode(proc ? PROCFS_ROOT : DEVFS_ROOT);
        } else {
            unsigned slot = pos - 2;
            name = files[slot].name;
            if (!name[0] || store_parent(slot) != directory ||
                (directory == ROOT_SLOT && (!strcmp(name, "proc") || !strcmp(name, "dev")))) {
                ++pos;
                continue;
            }
            inode = slot + 1;
            type = store_directory(slot) ? DT_DIR : store_symlink(slot) ? DT_SYMLINK :
                   store_socket(slot) ? DT_SOCK : DT_REG;
        }
        size_t bytes = linux_copy_dirent(buffer + used, count - used, name, inode, type, pos + 1);
        if (!bytes)
            break;
        used += bytes;
        ++pos;
    }
    fd_seek(table, fd, pos, 0);
    return !used && pos < end ? -LINUX_EINVAL : (long)used;
}

static long linux_getdents(struct fd_table *table, int fd, uintptr_t buffer, size_t count)
{
    long flags = fd_get_flags(table, fd);
    if (flags >= 0 && (flags & FD_PATH_ONLY))
        return -LINUX_EBADF;
    struct fd_info info;
    long result = fd_get_info(table, fd, &info);
    if (result < 0)
        return linux_file_result(result);
    if (info.type != FD_DIRECTORY && info.type != FD_PROC_DIRECTORY)
        return -LINUX_ENOTDIR;
    if (info.type == FD_DIRECTORY && !store_directory(info.slot))
        return -LINUX_ENOENT;
    if (!user_range(buffer, count, true))
        return -LINUX_EFAULT;
    return info.proc_node ? linux_proc_getdents(table, fd, info.proc_node, buffer, count) :
        linux_disk_getdents(table, fd, info.slot, buffer, count);
}

static long linux_getcwd(unsigned cwd, uintptr_t address, size_t capacity)
{
    long length = user_directory_path(cwd, address, capacity);
    if (length == SOLIN_FILE_BUFFER_SMALL)
        return -LINUX_ERANGE;
    if (length < 0)
        return -LINUX_EFAULT;
    return length + 1;
}

static long linux_chdir(struct fd_table *table, unsigned *cwd, uintptr_t target, bool by_fd)
{
    unsigned slot;
    if (by_fd) {
        struct fd_info info;
        long result = fd_get_info(table, (int)target, &info);
        if (result < 0)
            return linux_file_result(result);
        if (info.type == FD_PROC_DIRECTORY)
            return -LINUX_EACCES;
        if (info.type != FD_DIRECTORY)
            return -LINUX_ENOTDIR;
        if (!store_directory(info.slot))
            return -LINUX_ENOENT;
        slot = info.slot;
    } else {
        struct linux_path path;
        long result = linux_existing_path(table, *cwd, AT_FDCWD, target, true, &path);
        if (result < 0)
            return result;
        if (path.proc)
            return path.type == PROCFS_DIRECTORY ? -LINUX_EACCES : -LINUX_ENOTDIR;
        if (!store_directory(path.disk.slot))
            return -LINUX_ENOTDIR;
        slot = path.disk.slot;
    }
    if (store_package_trial_hidden(slot))
        return -LINUX_EBUSY;
    if (!linux_store_access(slot, 1, true))
        return -LINUX_EACCES;
    *cwd = slot;
    return 0;
}

static long linux_access(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                         unsigned mode, unsigned flags)
{
    if ((mode & ~7u) || (flags & ~(AT_EACCESS | AT_SYMLINK_NOFOLLOW)))
        return -LINUX_EINVAL;
    char filename[SOLIN_PATH_MAX];
    long result = linux_get_name(name, filename);
    if (result < 0)
        return result;
    struct linux_path path;
    bool effective = flags & AT_EACCESS;
    result = linux_lookup(table, cwd, dirfd, filename, !(flags & AT_SYMLINK_NOFOLLOW), false,
                          effective, &path);
    if (result < 0)
        return result;
    if (path.proc) {
        if (path.type == DEVFS_CHARACTER) {
            struct pty *terminal = procfs_pts_terminal(path.proc);
            if (terminal) {
                unsigned permissions;
                uint32_t uid, gid;
                pty_get_permissions(terminal, &permissions, &uid, &gid);
                if (!process_mode_access(permissions, uid, gid, mode, effective))
                    return -LINUX_EACCES;
            }
            return (mode & 1u) ? -LINUX_EACCES : 0;
        }
        if (mode & 2u)
            return -LINUX_EROFS;
        return (mode & 1u) && path.type == PROCFS_FILE ? -LINUX_EACCES : 0;
    }
    if (path.disk.slot == NO_SLOT)
        return -LINUX_ENOENT;
    if ((mode & 1u) && !store_directory(path.disk.slot) && !store_symlink(path.disk.slot) &&
        !store_executable(path.disk.slot))
        return -LINUX_EACCES;
    if ((mode & 2u) && (kernel_boot_protected(&path.disk) || store_package_protected(&path.disk)))
        return -LINUX_EACCES;
    return linux_store_access(path.disk.slot, mode, effective) ? 0 : -LINUX_EACCES;
}

static long linux_readlinkat(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                             uintptr_t buffer, size_t count)
{
    struct linux_path path;
    long result = linux_existing_path(table, cwd, dirfd, name, false, &path);
    if (result < 0)
        return result;
    if ((path.proc ? path.type != PROCFS_SYMLINK : !store_symlink(path.disk.slot)) ||
        !count || count > (UINT32_MAX >> 1))
        return -LINUX_EINVAL;
    char target[SOLIN_PATH_MAX];
    if (count > sizeof(target))
        count = sizeof(target);
    result = path.proc ? procfs_readlink(path.proc, target, count) :
             store_readlink(path.disk.slot, target, count);
    if (!path.proc && result < 0)
        return -LINUX_EIO;
    if (result < 0)
        return linux_file_result(result);
    if (!user_range(buffer, result, true))
        return -LINUX_EFAULT;
    memcpy((void *)buffer, target, result);
    return result;
}

static bool protected_path(const struct path *path)
{
    return kernel_boot_protected(path) || store_package_protected(path);
}

long linux_socket_path(unsigned cwd, const char *name, bool bind, unsigned umask)
{
    struct linux_path path;
    long result = linux_lookup_path(cwd, 0, name, !bind, false, true, &path);
    if (result < 0)
        return result;
    if (!bind) {
        if (path.proc || path.disk.slot == NO_SLOT)
            return -LINUX_ENOENT;
        if (!linux_store_access(path.disk.slot, 2, true))
            return -LINUX_EACCES;
        return store_socket(path.disk.slot) ? (long)path.disk.slot : -LINUX_ECONNREFUSED;
    }
    if (path.proc)
        return -LINUX_EROFS;
    if (path.disk.slot != NO_SLOT)
        return -LINUX_EADDRINUSE;
    if (protected_path(&path.disk))
        return -LINUX_EBUSY;
    result = linux_mutation_access(&path.disk);
    if (result < 0)
        return result;
    unsigned slot = store_create_socket(&path.disk, 0777 & ~umask, wall_seconds(),
                                         process_user_id(true), creation_group(path.disk.parent));
    return slot != NO_SLOT ? (long)slot : linux_file_result(file_mutation_error());
}

static long linux_mkdirat(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                          unsigned mode)
{
    struct path path;
    long result = linux_disk_path(table, cwd, dirfd, name, &path, true);
    if (result < 0)
        return result;
    if (path.slot != NO_SLOT)
        return -LINUX_EEXIST;
    if (protected_path(&path))
        return -LINUX_EBUSY;
    result = linux_mutation_access(&path);
    if (result < 0)
        return result;
    struct store_metadata parent = store_metadata(path.parent);
    uint32_t gid = creation_group(path.parent);
    if (store_permissions(path.parent, parent) & 02000)
        mode |= 02000u;
    else if (process_user_id(true) && !process_in_group(gid, true))
        mode &= ~02000u;
    return store_create_directory(&path, mode, wall_seconds(), process_user_id(true), gid) ? 0 :
        linux_file_result(file_mutation_error());
}

static long linux_unlinkat(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                           unsigned flags)
{
    if (flags & ~AT_REMOVEDIR)
        return -LINUX_EINVAL;
    struct path path;
    long result = linux_disk_path(table, cwd, dirfd, name, &path, false);
    if (result < 0)
        return result;
    if (path.slot == NO_SLOT)
        return -LINUX_ENOENT;
    bool directory = store_directory(path.slot);
    if (directory != (flags == AT_REMOVEDIR))
        return directory ? -LINUX_EISDIR : -LINUX_ENOTDIR;
    result = linux_mutation_access(&path);
    if (result < 0)
        return result;
    return linux_file_result(file_remove_path(&path));
}

static long linux_symlinkat(struct fd_table *table, unsigned cwd, uintptr_t target, int dirfd,
                            uintptr_t name)
{
    char link[SOLIN_PATH_MAX];
    long result = linux_get_name(target, link);
    if (result <= 0)
        return result ? result : -LINUX_ENOENT;
    struct path path;
    result = linux_disk_path(table, cwd, dirfd, name, &path, false);
    if (result < 0)
        return result;
    if (path.slot != NO_SLOT)
        return -LINUX_EEXIST;
    if (protected_path(&path))
        return -LINUX_EBUSY;
    result = linux_mutation_access(&path);
    if (result < 0)
        return result;
    return store_create_symlink(&path, link, wall_seconds(), process_user_id(true),
                                creation_group(path.parent)) ? 0 :
        linux_file_result(file_mutation_error());
}

static long metadata_path(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                          unsigned flags, struct path *path, struct pty **terminal)
{
    *terminal = NULL;
    if (name) {
        char buffer[SOLIN_PATH_MAX];
        long result = linux_get_name(name, buffer);
        if (result < 0)
            return result;
        if (result || !(flags & AT_EMPTY_PATH)) {
            struct linux_path resolved;
            result = linux_lookup(table, cwd, dirfd, buffer, !(flags & AT_SYMLINK_NOFOLLOW),
                                  false, true, &resolved);
            if (result < 0)
                return result;
            if (resolved.proc) {
                *terminal = procfs_pts_terminal(resolved.proc);
                return *terminal ? 0 : -LINUX_EROFS;
            }
            *path = resolved.disk;
            return path->slot == NO_SLOT ? -LINUX_ENOENT : 0;
        }
    }

    unsigned slot = cwd;
    if (dirfd != AT_FDCWD || !name) {
        struct fd_info info;
        long result = fd_get_info(table, dirfd, &info);
        if (result < 0)
            return linux_file_result(result);
        if (!name && (fd_get_flags(table, dirfd) & FD_PATH_ONLY))
            return -LINUX_EBADF;
        if (info.proc_node) {
            *terminal = procfs_pts_terminal(info.proc_node);
            return *terminal ? 0 : -LINUX_EROFS;
        }
        if (info.type != FD_FILE && info.type != FD_DIRECTORY)
            return -LINUX_EOPNOTSUPP;
        slot = info.slot;
    }
    *path = (struct path){.slot = slot, .parent = store_parent(slot)};
    if (slot < FILE_COUNT)
        memcpy(path->name, store_files()[slot].name, NAME_SIZE);
    return 0;
}

static long linux_chmod(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                        unsigned mode, unsigned flags)
{
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
        return -LINUX_EINVAL;
    struct path path;
    struct pty *terminal;
    long result = metadata_path(table, cwd, dirfd, name, flags, &path, &terminal);
    if (result < 0)
        return result;
    uint32_t caller = process_user_id(true);
    mode &= 07777;
    if (terminal) {
        unsigned previous;
        uint32_t uid, gid;
        pty_get_permissions(terminal, &previous, &uid, &gid);
        if (caller && caller != uid)
            return -LINUX_EPERM;
        pty_set_permissions(terminal, mode, UINT32_MAX, UINT32_MAX);
        return 0;
    }
    if (protected_path(&path) || path.slot == ROOT_SLOT)
        return -LINUX_EBUSY;
    struct store_metadata metadata = store_metadata(path.slot);
    if (caller && caller != metadata.uid)
        return -LINUX_EPERM;
    if (metadata.symlink)
        return -LINUX_EOPNOTSUPP;
    if (caller && !process_in_group(metadata.gid, true))
        mode &= ~02000u;
    metadata.mode = mode;
    return store_set_metadata(path.slot, &metadata) ? 0 : linux_file_result(file_mutation_error());
}

static bool may_change_owner(uint32_t current_uid, uint32_t current_gid, uint32_t uid, uint32_t gid)
{
    uint32_t caller = process_user_id(true);
    return !caller || (caller == current_uid && (uid == UINT32_MAX || uid == caller) &&
                       (gid == UINT32_MAX || gid == current_gid || process_in_group(gid, true)));
}

static long linux_chown(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                        uint32_t owner, uint32_t group, unsigned flags)
{
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
        return -LINUX_EINVAL;
    struct path path;
    struct pty *terminal;
    long result = metadata_path(table, cwd, dirfd, name, flags, &path, &terminal);
    if (result < 0)
        return result;
    if (terminal) {
        unsigned mode;
        uint32_t uid, gid;
        pty_get_permissions(terminal, &mode, &uid, &gid);
        if (!may_change_owner(uid, gid, owner, group))
            return -LINUX_EPERM;
        pty_set_permissions(terminal, UINT32_MAX, owner, group);
        return 0;
    }
    struct store_metadata metadata = store_metadata(path.slot);
    if (!may_change_owner(metadata.uid, metadata.gid, owner, group))
        return -LINUX_EPERM;
    if (path.slot == ROOT_SLOT)
        return (!owner || owner == UINT32_MAX) && (!group || group == UINT32_MAX)
            ? 0 : -LINUX_EBUSY;
    if (protected_path(&path))
        return -LINUX_EBUSY;
    uint32_t uid = owner == UINT32_MAX ? metadata.uid : owner;
    uint32_t gid = group == UINT32_MAX ? metadata.gid : group;
    if (metadata.uid == uid && metadata.gid == gid)
        return 0;
    metadata.uid = uid;
    metadata.gid = gid;
    if (metadata.mode != STORE_DEFAULT_MODE && !store_directory(path.slot))
        metadata.mode &= ~(04000u | ((metadata.mode & 0010u) ? 02000u : 0));
    return store_set_metadata(path.slot, &metadata) ? 0 : linux_file_result(file_mutation_error());
}

static long linux_utimensat(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                            uintptr_t address, unsigned flags)
{
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
        return -LINUX_EINVAL;
    struct linux_timespec times[2] = {{.nanoseconds = UTIME_NOW}, {.nanoseconds = UTIME_NOW}};
    if (address) {
        if (!user_range(address, sizeof(times), false))
            return -LINUX_EFAULT;
        memcpy(times, (const void *)address, sizeof(times));
    }
    for (unsigned i = 0; i < 2; ++i) {
        int64_t nsec = times[i].nanoseconds;
        if (nsec < 0 || (nsec >= 1000000000 && nsec != UTIME_NOW && nsec != UTIME_OMIT))
            return -LINUX_EINVAL;
    }
    if (times[0].nanoseconds == UTIME_OMIT && times[1].nanoseconds == UTIME_OMIT)
        return 0;
    struct path path;
    struct pty *terminal;
    long result = metadata_path(table, cwd, dirfd, name, flags, &path, &terminal);
    if (result < 0)
        return result;
    if (terminal)
        return -LINUX_EROFS;
    if (protected_path(&path) || path.slot == ROOT_SLOT)
        return -LINUX_EBUSY;
    struct store_metadata metadata = store_metadata(path.slot);
    uint32_t uid = process_user_id(true);
    if (uid && uid != metadata.uid) {
        if (times[0].nanoseconds != UTIME_NOW || times[1].nanoseconds != UTIME_NOW)
            return -LINUX_EPERM;
        if (!linux_store_access(path.slot, 2, true))
            return -LINUX_EACCES;
    }
    if (times[1].nanoseconds == UTIME_OMIT)
        return 0;
    metadata.modified = times[1].nanoseconds == UTIME_NOW ? wall_seconds() : times[1].seconds;
    metadata.nanoseconds = times[1].nanoseconds == UTIME_NOW ? 0 : times[1].nanoseconds;
    return store_set_metadata(path.slot, &metadata) ? 0 : linux_file_result(file_mutation_error());
}

static long linux_io_result(struct fd_table *table, int fd, long result)
{
    if (result >= 0)
        return result;
    bool nonblocking = (fd_get_flags(table, fd) & FD_NONBLOCK) != 0;
    /* TCP and the filesystem use overlapping native error numbers. */
    struct fd_info info;
    if (fd_get_info(table, fd, &info) == 0 && info.type == FD_SOCKET)
        return fd_linux_socket_result(result, nonblocking);
    if (result == SOLIN_FD_BLOCKED && nonblocking)
        return -LINUX_EAGAIN;
    return linux_file_result(result);
}

static long linux_io(struct fd_table *table, int fd, uintptr_t buffer, size_t count,
                     bool write, bool console_input)
{
    long flags = fd_get_flags(table, fd);
    if (flags < 0 || (flags & FD_PATH_ONLY) || (write && !fd_can_write(table, fd)))
        return -LINUX_EBADF;
    if (!user_range(buffer, count, !write))
        return -LINUX_EFAULT;
    long result = write ? fd_write(table, fd, (const void *)buffer, count)
                        : fd_read(table, fd, (void *)buffer, count, console_input);
    return linux_io_result(table, fd, result);
}

static long import_iov(uintptr_t address, size_t count, bool write)
{
    if (count > sizeof(vectors) / sizeof(*vectors))
        return -LINUX_EINVAL;
    size_t size = count * sizeof(*vectors);
    if (!user_range(address, size, false))
        return -LINUX_EFAULT;
    if (count)
        memcpy(vectors, (const void *)address, size);
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) {
        struct linux_iovec vec = vectors[i];
        if (vec.size > (UINT64_MAX >> 1) - total)
            return -LINUX_EINVAL;
        if (!user_range(vec.base, vec.size, !write))
            return -LINUX_EFAULT;
        total += vec.size;
    }
    return total;
}

static long linux_iov(struct fd_table *table, int fd, uintptr_t address, size_t count,
                      bool write, bool console_input)
{
    long total = import_iov(address, count, write);
    if (total < 0)
        return total;
    if (!total)
        return linux_io(table, fd, 0, 0, write, console_input);
    size_t completed = 0;
    for (size_t i = 0; i < count; ++i) {
        struct linux_iovec vec = vectors[i];
        if (!vec.size)
            continue;
        long bytes = linux_io(table, fd, vec.base, vec.size, write, console_input);
        if (bytes < 0)
            return completed ? (long)completed : bytes;
        completed += bytes;
        if ((size_t)bytes < vec.size)
            break;
    }
    return completed;
}

/* AArch64 Linux msghdr, including the ABI's padding after the two 32-bit fields. */
struct linux_msghdr {
    uint64_t name;
    uint32_t name_length, pad1;
    uint64_t iov, iov_count, control, control_size;
    uint32_t flags, pad2;
};
_Static_assert(sizeof(struct linux_msghdr) == 56, "Linux msghdr layout");

#include "linux_messages.h"

static long linux_recvmsg(struct fd_table *table, int fd, uintptr_t address, unsigned flags)
{
    struct linux_msghdr message;
    if (fd_get_flags(table, fd) < 0)
        return -LINUX_EBADF;
    if (fd_is_local_stream(table, fd))
        return linux_local_msg(table, fd, address, flags, false);
    if (!fd_is_tcp_stream(table, fd)) {
        struct fd_info info;
        return fd_get_info(table, fd, &info) == 0 && info.type == FD_SOCKET ?
               -LINUX_EOPNOTSUPP : -LINUX_ENOTSOCK;
    }
    if (flags & ~(LINUX_MSG_DONTWAIT | LINUX_MSG_CMSG_CLOEXEC))
        return -LINUX_EOPNOTSUPP;
    if (!user_range(address, sizeof(message), true))
        return -LINUX_EFAULT;
    memcpy(&message, (const void *)address, sizeof(message));
    long result = linux_iov(table, fd, message.iov, message.iov_count, false, false);
    if (result == SOLIN_FD_BLOCKED && (flags & LINUX_MSG_DONTWAIT))
        return -LINUX_EAGAIN;
    if (result >= 0) {
        /* Connected TCP delivers bytes without ancillary data or a sender address. */
        message.name_length = 0;
        message.control_size = 0;
        message.flags = 0;
        memcpy((void *)address, &message, sizeof(message));
    }
    return result;
}

static long linux_sendfile(struct fd_table *table, int out_fd, int in_fd, uintptr_t address,
                           size_t count)
{
    if (!fd_can_write(table, out_fd))
        return -LINUX_EBADF;
    if (fd_get_flags(table, out_fd) & SOLIN_FD_APPEND)
        return -LINUX_EINVAL;
    int64_t offset;
    if (address) {
        if (!user_range(address, sizeof(offset), true))
            return -LINUX_EFAULT;
        memcpy(&offset, (const void *)address, sizeof(offset));
        if (offset < 0)
            return -LINUX_EINVAL;
    } else {
        offset = fd_seek(table, in_fd, 0, 1);
        if (offset < 0)
            return linux_file_result(offset);
    }
    char buffer[1024];
    if (count > sizeof(buffer))
        count = sizeof(buffer);
    long result = fd_file_pread(table, in_fd, buffer, count, offset);
    if (result <= 0)
        return linux_file_result(result);
    long bytes = fd_write(table, out_fd, buffer, result);
    if (bytes < 0)
        return linux_io_result(table, out_fd, bytes);
    if (address) {
        offset += bytes;
        memcpy((void *)address, &offset, sizeof(offset));
    } else {
        fd_seek(table, in_fd, offset + bytes, 0);
    }
    return bytes;
}

bool linux_files_ready(struct fd_table *table, unsigned long call, int fd, bool console_input)
{
    switch (call) {
    case LINUX_SYS_READ:
    case LINUX_SYS_RECVMSG:
    case LINUX_SYS_READV:
        return fd_ready(table, fd, false, console_input);
    case LINUX_SYS_WRITE:
    case LINUX_SYS_WRITEV:
    case LINUX_SYS_SENDMSG:
    case LINUX_SYS_SENDFILE:
        return fd_ready(table, fd, true, console_input);
    default:
        return false;
    }
}

long linux_files_syscall(struct fd_table *table, unsigned *cwd, unsigned umask, unsigned long call,
                         const uint64_t args[6], bool console_input)
{
    uintptr_t a0 = args[0], a1 = args[1], a2 = args[2], a3 = args[3];
    switch (call) {
    case LINUX_SYS_OPENAT: return linux_openat(table, *cwd, (int)a0, a1, a2, a3 & 07777u & ~umask);
    case LINUX_SYS_MKDIRAT: return linux_mkdirat(table, *cwd, (int)a0, a1, a2 & 07777u & ~umask);
    case LINUX_SYS_UNLINKAT: return linux_unlinkat(table, *cwd, (int)a0, a1, a2);
    case LINUX_SYS_SYMLINKAT: return linux_symlinkat(table, *cwd, a0, (int)a1, a2);
    case LINUX_SYS_FCHMOD: return linux_chmod(table, *cwd, (int)a0, 0, a1, 0);
    case LINUX_SYS_FCHMODAT: return a1 ? linux_chmod(table, *cwd, (int)a0, a1, a2, 0) : -LINUX_EFAULT;
    case LINUX_SYS_FCHMODAT2:
        return a1 ? linux_chmod(table, *cwd, (int)a0, a1, a2, a3) : -LINUX_EFAULT;
    case LINUX_SYS_FCHOWN: return linux_chown(table, *cwd, (int)a0, 0, a1, a2, 0);
    case LINUX_SYS_FCHOWNAT:
        return a1 ? linux_chown(table, *cwd, (int)a0, a1, a2, a3, args[4]) : -LINUX_EFAULT;
    case LINUX_SYS_UTIMENSAT: return linux_utimensat(table, *cwd, (int)a0, a1, a2, a3);
    case LINUX_SYS_CLOSE: return linux_file_result(fd_close(table, (int)a0));
    case LINUX_SYS_DUP: return linux_file_result(fd_dup(table, (int)a0, 0));
    case LINUX_SYS_DUP3: {
        if (((int)a0 == (int)a1) || (a2 & ~((uintptr_t)O_CLOEXEC)))
            return -LINUX_EINVAL;
        long result = fd_dup_to(table, (int)a0, (int)a1);
        if (result >= 0)
            table->close_on_exec[result] = (a2 & O_CLOEXEC) != 0;
        return linux_file_result(result);
    }
    case LINUX_SYS_FCNTL: return linux_fcntl(table, (int)a0, a1, a2);
    case LINUX_SYS_FLOCK: return fd_linux_flock(table, (int)a0, a1);
    case LINUX_SYS_PIPE2: return linux_pipe2(table, a0, a1);
    case LINUX_SYS_GETDENTS64: return linux_getdents(table, (int)a0, a1, a2);
    case LINUX_SYS_LSEEK: return linux_file_result(fd_seek(table, (int)a0, (int64_t)a1, a2));
    case LINUX_SYS_READ:
    case LINUX_SYS_WRITE:
        return linux_io(table, (int)a0, a1, a2, call == LINUX_SYS_WRITE, console_input);
    case LINUX_SYS_SENDMSG:
        if (fd_get_flags(table, (int)a0) < 0) return -LINUX_EBADF;
        if (!fd_is_local_stream(table, (int)a0)) return -LINUX_EOPNOTSUPP;
        return linux_local_msg(table, (int)a0, a1, a2, true);
    case LINUX_SYS_RECVMSG: return linux_recvmsg(table, (int)a0, a1, a2);
    case LINUX_SYS_READV:
    case LINUX_SYS_WRITEV:
        return linux_iov(table, (int)a0, a1, a2, call == LINUX_SYS_WRITEV, console_input);
    case LINUX_SYS_PREAD64:
    case LINUX_SYS_PWRITE64: {
        bool reading = call == LINUX_SYS_PREAD64;
        if ((int64_t)a3 < 0)
            return -LINUX_EINVAL;
        if (!user_range(a1, a2, reading))
            return -LINUX_EFAULT;
        return linux_file_result(reading ? fd_pread(table, (int)a0, (void *)a1, a2, a3) :
                                             fd_pwrite(table, (int)a0, (const void *)a1, a2, a3));
    }
    case LINUX_SYS_FTRUNCATE:
        return (int64_t)a1 < 0 ? -LINUX_EINVAL : linux_file_result(fd_truncate(table, (int)a0, a1));
    case LINUX_SYS_FSYNC:
    case LINUX_SYS_FDATASYNC:
        return linux_file_result(fd_sync(table, (int)a0));
    case LINUX_SYS_SENDFILE: return linux_sendfile(table, (int)a0, (int)a1, a2, a3);
    case LINUX_SYS_NEWFSTATAT: return linux_fstatat(table, *cwd, (int)a0, a1, a2, a3);
    case LINUX_SYS_FSTAT: return linux_fstat(table, (int)a0, a1);
    case LINUX_SYS_GETCWD: return linux_getcwd(*cwd, a0, a1);
    case LINUX_SYS_CHDIR:
    case LINUX_SYS_FCHDIR: return linux_chdir(table, cwd, a0, call == LINUX_SYS_FCHDIR);
    case LINUX_SYS_FACCESSAT:
    case LINUX_SYS_FACCESSAT2:
        return linux_access(table, *cwd, (int)a0, a1, a2, call == LINUX_SYS_FACCESSAT2 ? a3 : 0);
    case LINUX_SYS_READLINKAT: return linux_readlinkat(table, *cwd, (int)a0, a1, a2, a3);
    default:
        return -LINUX_ENOSYS;
    }
}
