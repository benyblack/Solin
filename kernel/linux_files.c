#include "linux_files.h"
#include "fd.h"
#include "fd_abi.h"
#include "file_syscalls.h"
#include "kernel_boot.h"
#include "linux_abi.h"
#include "solin.h"
#include "store.h"
#include "user_abi.h"
#include <string.h>

enum {
    AT_FDCWD = -100,
    AT_SYMLINK_NOFOLLOW = 0x100,
    AT_EACCESS = 0x200,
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
};

enum {
    F_DUPFD = 0,
    F_GETFD = 1,
    F_SETFD = 2,
    F_GETFL = 3,
    F_SETFL = 4,
    F_DUPFD_CLOEXEC = 1030,
    FD_CLOEXEC = 1,
};

enum {
    MODE_FIFO = 0010000,
    MODE_CHAR = 0020000,
    MODE_DIR = 0040000,
    MODE_REG = 0100000,
    MODE_SOCKET = 0140000,
    DT_DIR = 4,
    DT_REG = 8,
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

/* Import the full vector before a readv buffer can overwrite part of it. */
static struct linux_iovec vectors[1024];

_Static_assert(sizeof(struct linux_stat) == 128 && offsetof(struct linux_stat, size) == 48,
               "AArch64 stat layout");
_Static_assert(offsetof(struct linux_dirent, name) == 19, "Linux getdents64 layout");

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
    case SOLIN_FILE_BUSY: return -LINUX_EBUSY;
    case SOLIN_FILE_INVALID: return -LINUX_EINVAL;
    case SOLIN_FILE_FULL: return -LINUX_ENOSPC;
    case SOLIN_FD_BAD_FD: return -LINUX_EBADF;
    case SOLIN_FD_TABLE_FULL: return -LINUX_EMFILE;
    case SOLIN_FD_BROKEN_PIPE: return -LINUX_EPIPE;
    case FD_NOT_SEEKABLE: return -LINUX_ESPIPE;
    case SOLIN_NET_UNREACHABLE: return -LINUX_ENETUNREACH;
    case SOLIN_NET_DOWN: return -LINUX_ENETDOWN;
    case SOLIN_NET_ADDRESS_NOT_AVAILABLE: return -LINUX_EADDRNOTAVAIL;
    case SOLIN_NET_CONNECTION_RESET: return -LINUX_ECONNRESET;
    case SOLIN_NET_NOT_CONNECTED: return -LINUX_ENOTCONN;
    case SOLIN_NET_CONNECTION_REFUSED: return -LINUX_ECONNREFUSED;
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

static long linux_lookup(struct fd_table *table, unsigned cwd, int dirfd, const char *name,
                         struct path *path)
{
    if (!name[0])
        return -LINUX_ENOENT;
    if (name[0] != '/' && dirfd != AT_FDCWD) {
        struct fd_info info;
        long result = fd_get_info(table, dirfd, &info);
        if (result < 0)
            return linux_file_result(result);
        if (info.type != FD_DIRECTORY)
            return -LINUX_ENOTDIR;
        if (!store_directory(info.slot))
            return -LINUX_ENOENT;
        cwd = info.slot;
    }
    const char *error = store_lookup_at(cwd, name, false, path);
    if (!error)
        return 0;
    if (!strcmp(error, "Not a directory."))
        return -LINUX_ENOTDIR;
    if (!strcmp(error, "Path component exceeds 31 characters."))
        return -LINUX_ENAMETOOLONG;
    return -LINUX_ENOENT;
}

static long linux_existing_path(struct fd_table *table, unsigned cwd, int dirfd,
                                uintptr_t address, struct path *path)
{
    char name[SOLIN_PATH_MAX];
    long result = linux_get_name(address, name);
    if (result >= 0)
        result = linux_lookup(table, cwd, dirfd, name, path);
    return result < 0 ? result : path->slot == NO_SLOT ? -LINUX_ENOENT : 0;
}

static unsigned solin_status_flags(unsigned flags)
{
    return (flags & O_NONBLOCK ? FD_NONBLOCK : 0) |
           (flags & O_APPEND ? SOLIN_FD_APPEND : 0);
}

static long linux_openat(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t address,
                         unsigned flags)
{
    const unsigned supported = O_ACCMODE | O_CREAT | O_EXCL | O_NOCTTY | O_TRUNC | O_APPEND |
        O_NONBLOCK | O_DIRECTORY | O_NOFOLLOW | O_LARGEFILE | O_CLOEXEC;
    unsigned access = flags & O_ACCMODE;
    if ((flags & ~supported) || access == O_ACCMODE)
        return -LINUX_EINVAL;
    char name[SOLIN_PATH_MAX];
    struct path path;
    long result = linux_get_name(address, name);
    if (result >= 0)
        result = linux_lookup(table, cwd, dirfd, name, &path);
    if (result < 0)
        return result;
    if ((flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL) && path.slot != NO_SLOT)
        return -LINUX_EEXIST;
    if ((flags & O_DIRECTORY) && !store_directory(path.slot))
        return path.slot == NO_SLOT ? -LINUX_ENOENT : -LINUX_ENOTDIR;
    if (store_directory(path.slot)) {
        if (access || (flags & (O_CREAT | O_TRUNC)))
            return -LINUX_EISDIR;
        result = fd_open_directory(table, path.slot, solin_status_flags(flags));
    } else {
        if ((access || (flags & (O_CREAT | O_TRUNC))) &&
            (kernel_boot_protected(&path) || store_package_protected(&path)))
            return -LINUX_EBUSY;
        unsigned open_flags = solin_status_flags(flags) |
            (access == O_WRONLY ? SOLIN_FD_WRONLY : access == O_RDWR ? SOLIN_FD_RDWR : 0) |
            (flags & O_CREAT ? SOLIN_FD_CREAT : 0) | (flags & O_TRUNC ? SOLIN_FD_TRUNC : 0);
        result = fd_open_file(table, &path, open_flags);
    }
    if (result >= 0)
        table->close_on_exec[result] = (flags & O_CLOEXEC) != 0;
    return linux_file_result(result);
}

static long linux_fcntl(struct fd_table *table, int fd, unsigned command, uintptr_t arg)
{
    long flags = fd_get_flags(table, fd);
    if (flags < 0)
        return linux_file_result(flags);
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
        struct fd_info info;
        fd_get_info(table, fd, &info);
        return (flags & SOLIN_FD_WRONLY ? O_WRONLY : flags & SOLIN_FD_RDWR ? O_RDWR : 0) |
               (flags & SOLIN_FD_APPEND ? O_APPEND : 0) | (flags & FD_NONBLOCK ? O_NONBLOCK : 0) |
               (info.type == FD_DIRECTORY ? O_DIRECTORY : O_LARGEFILE);
    }
    case F_SETFL:
        return linux_file_result(fd_set_flags(table, fd, solin_status_flags(arg)));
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

static long linux_stat_info(const struct fd_info *info, uintptr_t address)
{
    if (!user_range(address, sizeof(struct linux_stat), true))
        return -LINUX_EFAULT;
    static const unsigned modes[] = {
        [FD_FILE] = MODE_REG | 0644, [FD_DIRECTORY] = MODE_DIR | 0755,
        [FD_TERMINAL] = MODE_CHAR | 0666, [FD_PIPE] = MODE_FIFO | 0600,
        [FD_SOCKET] = MODE_SOCKET | 0600, [FD_LOG] = MODE_REG | 0600,
    };
    bool disk_file = info->type == FD_FILE || info->type == FD_DIRECTORY;
    struct linux_stat stat = {
        .dev = disk_file ? 1 : 0,
        .ino = disk_file ? info->slot + 1 : 0,
        .mode = modes[info->type] | (info->executable ? 0111 : 0),
        .nlink = 1,
        .rdev = info->type == FD_TERMINAL ? (5 << 8) | 1 : 0,
        .size = info->size,
        .blksize = SOLIN_PAGE_SIZE,
        .blocks = (info->size + 511u) / 512u,
        .atime = info->modified, .mtime = info->modified, .ctime = info->modified,
    };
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
        struct path path;
        result = linux_lookup(table, cwd, dirfd, path_name, &path);
        if (result < 0)
            return result;
        slot = path.slot;
    }
    if (slot == NO_SLOT)
        return -LINUX_ENOENT;
    const struct fd_info info = {
        .type = store_directory(slot) ? FD_DIRECTORY : FD_FILE,
        .slot = slot,
        .modified = store_modified(slot),
        .size = store_file_size(slot),
        .executable = store_executable(slot),
    };
    return linux_stat_info(&info, address);
}

static long linux_getdents(struct fd_table *table, int fd, uintptr_t buffer, size_t count)
{
    struct fd_info info;
    long result = fd_get_info(table, fd, &info);
    if (result < 0)
        return linux_file_result(result);
    if (info.type != FD_DIRECTORY)
        return -LINUX_ENOTDIR;
    if (!store_directory(info.slot))
        return -LINUX_ENOENT;
    if (!user_range(buffer, count, true))
        return -LINUX_EFAULT;

    uint64_t pos = fd_seek(table, fd, 0, 1);
    size_t used = 0;
    const struct file *files = store_files();
    while (pos < FILE_COUNT + 2u) {
        const char *name;
        unsigned slot;
        if (pos == 0) {
            name = ".";
            slot = info.slot;
        } else if (pos == 1) {
            name = "..";
            slot = store_parent(info.slot);
        } else {
            slot = pos - 2;
            name = files[slot].name;
            if (!name[0] || store_parent(slot) != info.slot) {
                ++pos;
                continue;
            }
        }
        size_t length = strlen(name) + 1;
        size_t reclen = (offsetof(struct linux_dirent, name) + length + 7) & ~7ul;
        if (reclen > count - used)
            break;
        struct linux_dirent dirent;
        memset(&dirent, 0, sizeof(dirent));
        dirent.ino = slot + 1;
        dirent.off = ++pos;
        dirent.reclen = reclen;
        dirent.type = store_directory(slot) ? DT_DIR : DT_REG;
        memcpy(dirent.name, name, length);
        memcpy((void *)(buffer + used), &dirent, reclen);
        used += reclen;
    }
    fd_seek(table, fd, pos, 0);
    return !used && pos < FILE_COUNT + 2u ? -LINUX_EINVAL : (long)used;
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
        if (info.type != FD_DIRECTORY)
            return -LINUX_ENOTDIR;
        if (!store_directory(info.slot))
            return -LINUX_ENOENT;
        slot = info.slot;
    } else {
        struct path path;
        long result = linux_existing_path(table, *cwd, AT_FDCWD, target, &path);
        if (result < 0)
            return result;
        if (!store_directory(path.slot))
            return -LINUX_ENOTDIR;
        slot = path.slot;
    }
    if (store_package_trial_hidden(slot))
        return -LINUX_EBUSY;
    *cwd = slot;
    return 0;
}

static long linux_access(struct fd_table *table, unsigned cwd, int dirfd, uintptr_t name,
                         unsigned mode, unsigned flags)
{
    if ((mode & ~7u) || (flags & ~(AT_EACCESS | AT_SYMLINK_NOFOLLOW)))
        return -LINUX_EINVAL;
    struct path path;
    long result = linux_existing_path(table, cwd, dirfd, name, &path);
    if (result < 0)
        return result;
    if ((mode & 1u) && !store_directory(path.slot) && !store_executable(path.slot))
        return -LINUX_EACCES;
    if ((mode & 2u) && (kernel_boot_protected(&path) || store_package_protected(&path)))
        return -LINUX_EACCES;
    return 0;
}

static long linux_io_result(struct fd_table *table, int fd, long result)
{
    if (result == SOLIN_FD_BLOCKED && (fd_get_flags(table, fd) & FD_NONBLOCK))
        return -LINUX_EAGAIN;
    /* TCP and the filesystem use overlapping native error numbers. */
    if (result < 0 && result != SOLIN_FD_BLOCKED) {
        struct fd_info info;
        if (fd_get_info(table, fd, &info) == 0 && info.type == FD_SOCKET) {
            switch (result) {
            case SOLIN_NET_NO_DEVICE: return -LINUX_ENODEV;
            case SOLIN_NET_INVALID: return -LINUX_EINVAL;
            case SOLIN_NET_TIMED_OUT: return -LINUX_ETIMEDOUT;
            }
        }
    }
    return linux_file_result(result);
}

static long linux_io(struct fd_table *table, int fd, uintptr_t buffer, size_t count,
                     bool write, bool console_input)
{
    if (write ? !fd_can_write(table, fd) : fd_get_flags(table, fd) < 0)
        return -LINUX_EBADF;
    if (!user_range(buffer, count, !write))
        return -LINUX_EFAULT;
    long result = write ? fd_write(table, fd, (const void *)buffer, count)
                        : fd_read(table, fd, (void *)buffer, count, console_input);
    return linux_io_result(table, fd, result);
}

static long linux_iov(struct fd_table *table, int fd, uintptr_t address, size_t count,
                      bool write, bool console_input)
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
    case LINUX_SYS_READV:
        return fd_ready(table, fd, false, console_input);
    case LINUX_SYS_WRITE:
    case LINUX_SYS_WRITEV:
    case LINUX_SYS_SENDFILE:
        return fd_ready(table, fd, true, console_input);
    default:
        return false;
    }
}

long linux_files_syscall(struct fd_table *table, unsigned *cwd, unsigned long call,
                         const uint64_t args[6], bool console_input)
{
    uintptr_t a0 = args[0], a1 = args[1], a2 = args[2], a3 = args[3];
    switch (call) {
    case LINUX_SYS_OPENAT: return linux_openat(table, *cwd, (int)a0, a1, a2);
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
    case LINUX_SYS_PIPE2: return linux_pipe2(table, a0, a1);
    case LINUX_SYS_GETDENTS64: return linux_getdents(table, (int)a0, a1, a2);
    case LINUX_SYS_LSEEK: return linux_file_result(fd_seek(table, (int)a0, (int64_t)a1, a2));
    case LINUX_SYS_READ:
    case LINUX_SYS_WRITE:
        return linux_io(table, (int)a0, a1, a2, call == LINUX_SYS_WRITE, console_input);
    case LINUX_SYS_READV:
    case LINUX_SYS_WRITEV:
        return linux_iov(table, (int)a0, a1, a2, call == LINUX_SYS_WRITEV, console_input);
    case LINUX_SYS_PREAD64:
        if ((int64_t)a3 < 0)
            return -LINUX_EINVAL;
        if (!user_range(a1, a2, true))
            return -LINUX_EFAULT;
        return linux_file_result(fd_file_pread(table, (int)a0, (void *)a1, a2, a3));
    case LINUX_SYS_SENDFILE: return linux_sendfile(table, (int)a0, (int)a1, a2, a3);
    case LINUX_SYS_NEWFSTATAT: return linux_fstatat(table, *cwd, (int)a0, a1, a2, a3);
    case LINUX_SYS_FSTAT: return linux_fstat(table, (int)a0, a1);
    case LINUX_SYS_GETCWD: return linux_getcwd(*cwd, a0, a1);
    case LINUX_SYS_CHDIR:
    case LINUX_SYS_FCHDIR: return linux_chdir(table, cwd, a0, call == LINUX_SYS_FCHDIR);
    case LINUX_SYS_FACCESSAT:
    case LINUX_SYS_FACCESSAT2:
        return linux_access(table, *cwd, (int)a0, a1, a2, call == LINUX_SYS_FACCESSAT2 ? a3 : 0);
    case LINUX_SYS_READLINKAT: {
        struct path path;
        long result = linux_existing_path(table, *cwd, (int)a0, a1, &path);
        return result < 0 ? result : -LINUX_EINVAL;
    }
    default:
        return -LINUX_ENOSYS;
    }
}
