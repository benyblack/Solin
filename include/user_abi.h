#ifndef SOLIN_USER_ABI_H
#define SOLIN_USER_ABI_H

#include "process_abi.h"
#include "fd_abi.h"
#include "net_abi.h"
#include "ipv4_abi.h"
#include "service_abi.h"

#define SOLIN_SYS_GPU_STREAM 102
#define SOLIN_SYS_WRITE 1
#define SOLIN_SYS_EXIT  2
#define SOLIN_SYS_PS    3
#define SOLIN_SYS_FILE_COPY 104
#define SOLIN_SYS_FILE_READ 4
#define SOLIN_SYS_FILE_WRITE 5
#define SOLIN_SYS_DIR_ENTRY 6
#define SOLIN_SYS_CONSOLE_READ 7
#define SOLIN_SYS_FILE_STAT 8
#define SOLIN_SYS_RENAME 30
#define SOLIN_SYS_FS_CHECK 31
#define SOLIN_SYS_KERNEL_INSTALL 32
#define SOLIN_SYS_RELEASE_INSTALL 33
#define SOLIN_SYS_SHELL_READY 34
#define SOLIN_SYS_PKG_INSTALL 50
#define SOLIN_SYS_PKG_REMOVE 51
#define SOLIN_SYS_PKG_LIST 52
#define SOLIN_SYS_PKG_INSTALL_BATCH 53
#define SOLIN_SYS_PKG_REMOVE_CHECKED 54
#define SOLIN_SYS_RENAME_IF 55
#define SOLIN_SYS_PKG_TRIAL_INSTALL 66
#define SOLIN_SYS_PKG_TRIAL_FINISH 67
#define SOLIN_SYS_PKG_RESTORE_INSTALL 76
#define SOLIN_SYS_PKG_SERVICE_CLOSURE 77
#define SOLIN_SYS_SERVICE_ARCHIVE_WRITE 78
#define SOLIN_SYS_FILE_STAT_LONG 80
#define SOLIN_SYS_PTY_OPEN 96
#define SOLIN_SYS_PTY_RESIZE 97
#define SOLIN_SYS_PTY_READ 98

#define SOLIN_ARG_MAX 16
#define SOLIN_PATH_MAX 192
#define SOLIN_NAME_MAX 32
#define SOLIN_COMPONENT_MAX 64
#define SOLIN_CWD_MAX 65537
#define SOLIN_FILE_COMPARE_LIMIT (512 * 1024)

#ifndef __ASSEMBLER__
#define SOLIN_FILE_SELF (~0u)

enum solin_file_kind {
    SOLIN_FILE_DATA,
    SOLIN_FILE_EXECUTABLE,
    SOLIN_FILE_DIRECTORY,
};

struct solin_file_info {
    unsigned size;
    unsigned modified;
    unsigned kind;
    char name[SOLIN_NAME_MAX];
};

struct solin_file_info_long {
    unsigned size;
    unsigned modified;
    unsigned kind;
    char name[SOLIN_COMPONENT_MAX];
};

#define SOLIN_PKG_VERSION_SIZE 32
#define SOLIN_PKG_LIST_LIMIT 1024
#define SOLIN_PKG_CLOSURE_LIMIT 64
#define SOLIN_PKG_BATCH_LIMIT 8
#define SOLIN_PKG_FILE_LIMIT 8
#define SOLIN_PKG_DEP_LIMIT 8
#define SOLIN_PKG_DIGEST_SIZE 32

struct solin_pkg_info {
    char name[SOLIN_NAME_MAX];
    char version[SOLIN_PKG_VERSION_SIZE];
};

struct solin_restore_spec {
    char service[SOLIN_SERVICE_NAME_SIZE];
    char stage[SOLIN_PATH_MAX];
    char executable[SOLIN_PATH_MAX];
};

struct solin_pkg_file {
    char path[SOLIN_PATH_MAX];
    const void *data;
    unsigned size, offset, kind;
};

struct solin_pkg_install {
    struct solin_pkg_info info;
    /* With a source path, each offset is relative to that SHA-256-verified file. */
    char source[SOLIN_PATH_MAX];
    unsigned char source_digest[SOLIN_PKG_DIGEST_SIZE];
    unsigned file_count, dep_count;
    struct solin_pkg_info deps[SOLIN_PKG_DEP_LIMIT];
    struct solin_pkg_file files[SOLIN_PKG_FILE_LIMIT];
};

enum solin_file_error {
    SOLIN_FILE_INVALID = -1,
    SOLIN_FILE_MISSING = -2,
    SOLIN_FILE_PARENT_MISSING = -3,
    SOLIN_FILE_NOT_DIRECTORY = -4,
    SOLIN_FILE_IS_DIRECTORY = -5,
    SOLIN_FILE_NAME_TOO_LONG = -6,
    SOLIN_FILE_BUFFER_SMALL = -7,
    SOLIN_FILE_IO = -8,
    SOLIN_FILE_FULL = -9,
    SOLIN_FILE_BAD_EXECUTABLE = -10,
    SOLIN_FILE_EXISTS = -11,
    SOLIN_FILE_NOT_EMPTY = -12,
    SOLIN_FILE_BUSY = -13,
    SOLIN_FILE_DIRECTORY_ALIAS = -14,
    SOLIN_FILE_ROOT = -15,
    SOLIN_FILE_DEPENDENCY = -16,
    SOLIN_FILE_CHANGED = -17,
};
#endif

#endif
