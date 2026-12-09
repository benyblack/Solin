#ifndef SOLIN_FD_ABI_H
#define SOLIN_FD_ABI_H

#define SOLIN_SYS_FD_OPEN   10
#define SOLIN_SYS_FD_READ   11
#define SOLIN_SYS_FD_WRITE  12
#define SOLIN_SYS_FD_CLOSE  13
#define SOLIN_SYS_FD_PIPE   14
#define SOLIN_SYS_FD_ISATTY 15
#define SOLIN_SYS_FD_SIZE   79
#define SOLIN_SYS_FD_NONBLOCK 99
#define SOLIN_SYS_FD_WAIT    105

#define SOLIN_FD_RDONLY 0
#define SOLIN_FD_WRONLY 1
#define SOLIN_FD_CREAT  2
#define SOLIN_FD_TRUNC  4
#define SOLIN_FD_APPEND 8
#define SOLIN_FD_RDWR   16

#ifndef __ASSEMBLER__
enum solin_fd_error {
    SOLIN_FD_BAD_FD = -30,
    SOLIN_FD_TABLE_FULL = -31,
    SOLIN_FD_BROKEN_PIPE = -32,
    SOLIN_FD_WOULD_BLOCK = -33,
};
#endif

#endif
