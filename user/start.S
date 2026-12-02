#include <user_abi.h>

.section .text.start, "ax"
.global _start
_start:
    bl main
    mov x8, #SOLIN_SYS_EXIT
    svc #0
    brk #0

.text
.macro syscall name, number
.global \name
.type \name, %function
\name:
    mov x8, #\number
    svc #0
    ret
.size \name, . - \name
.endm

syscall console_write, SOLIN_SYS_WRITE
syscall console_read, SOLIN_SYS_CONSOLE_READ
syscall process_list, SOLIN_SYS_PS
syscall file_read, SOLIN_SYS_FILE_READ
syscall file_write, SOLIN_SYS_FILE_WRITE
syscall dir_entry, SOLIN_SYS_DIR_ENTRY
syscall file_stat, SOLIN_SYS_FILE_STAT
syscall user_alloc, SOLIN_SYS_ALLOC
syscall fd_open, SOLIN_SYS_FD_OPEN
syscall fd_read, SOLIN_SYS_FD_READ
syscall fd_write, SOLIN_SYS_FD_WRITE
syscall fd_close, SOLIN_SYS_FD_CLOSE
syscall fd_pipe, SOLIN_SYS_FD_PIPE
syscall fd_isatty, SOLIN_SYS_FD_ISATTY
syscall process_spawn, SOLIN_SYS_SPAWN
syscall process_wait, SOLIN_SYS_WAIT
syscall process_kill, SOLIN_SYS_KILL
syscall process_foreground, SOLIN_SYS_FOREGROUND
syscall chdir, SOLIN_SYS_CHDIR
syscall getcwd, SOLIN_SYS_GETCWD
syscall file_mkdir, SOLIN_SYS_MKDIR
syscall file_remove, SOLIN_SYS_REMOVE
syscall file_touch, SOLIN_SYS_TOUCH
syscall system_uptime, SOLIN_SYS_UPTIME
syscall system_memory, SOLIN_SYS_MEMORY
syscall system_poweroff, SOLIN_SYS_POWEROFF
syscall system_reboot, SOLIN_SYS_REBOOT
syscall process_info, SOLIN_SYS_PROCESS_INFO
syscall file_rename, SOLIN_SYS_RENAME
syscall file_check, SOLIN_SYS_FS_CHECK
syscall kernel_install, SOLIN_SYS_KERNEL_INSTALL
syscall release_install, SOLIN_SYS_RELEASE_INSTALL
syscall shell_ready, SOLIN_SYS_SHELL_READY
