#include <user_abi.h>
#include <gui_abi.h>
#include <window_abi.h>
#include <audio_abi.h>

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
syscall process_alarm, SOLIN_SYS_PROCESS_ALARM
syscall process_delay, SOLIN_SYS_PROCESS_DELAY
syscall process_service_listens, SOLIN_SYS_SERVICE_LISTENS
syscall file_copy, SOLIN_SYS_FILE_COPY
syscall file_read, SOLIN_SYS_FILE_READ
syscall file_write, SOLIN_SYS_FILE_WRITE
syscall dir_entry, SOLIN_SYS_DIR_ENTRY
syscall file_stat, SOLIN_SYS_FILE_STAT
syscall file_stat_long_raw, SOLIN_SYS_FILE_STAT_LONG
syscall user_alloc, SOLIN_SYS_ALLOC
syscall user_alloc_arena, SOLIN_SYS_ALLOC_ARENA
syscall fd_open, SOLIN_SYS_FD_OPEN
syscall fd_read, SOLIN_SYS_FD_READ
syscall fd_write, SOLIN_SYS_FD_WRITE
syscall fd_close, SOLIN_SYS_FD_CLOSE
syscall fd_pipe, SOLIN_SYS_FD_PIPE
syscall fd_isatty, SOLIN_SYS_FD_ISATTY
syscall fd_size, SOLIN_SYS_FD_SIZE
syscall fd_nonblock, SOLIN_SYS_FD_NONBLOCK
syscall fd_wait, SOLIN_SYS_FD_WAIT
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
syscall system_uptime_ms, SOLIN_SYS_UPTIME_MS
syscall system_memory, SOLIN_SYS_MEMORY
syscall system_poweroff, SOLIN_SYS_POWEROFF
syscall system_reboot, SOLIN_SYS_REBOOT
syscall process_info, SOLIN_SYS_PROCESS_INFO
syscall file_rename, SOLIN_SYS_RENAME
syscall file_rename_if, SOLIN_SYS_RENAME_IF
syscall service_archive_write, SOLIN_SYS_SERVICE_ARCHIVE_WRITE
syscall file_check, SOLIN_SYS_FS_CHECK
syscall kernel_install, SOLIN_SYS_KERNEL_INSTALL
syscall release_install, SOLIN_SYS_RELEASE_INSTALL
syscall shell_ready, SOLIN_SYS_SHELL_READY
syscall package_install, SOLIN_SYS_PKG_INSTALL
syscall package_remove, SOLIN_SYS_PKG_REMOVE
syscall package_list, SOLIN_SYS_PKG_LIST
syscall package_service_closure, SOLIN_SYS_PKG_SERVICE_CLOSURE
syscall package_install_batch, SOLIN_SYS_PKG_INSTALL_BATCH
syscall package_remove_checked, SOLIN_SYS_PKG_REMOVE_CHECKED
syscall package_restore_install, SOLIN_SYS_PKG_RESTORE_INSTALL
syscall package_trial_install, SOLIN_SYS_PKG_TRIAL_INSTALL
syscall package_trial_finish, SOLIN_SYS_PKG_TRIAL_FINISH
syscall netdev_get_stats, SOLIN_SYS_NETDEV_STATS
syscall ether_hello_send, SOLIN_SYS_ETHER_HELLO_SEND
syscall ether_hello_receive, SOLIN_SYS_ETHER_HELLO_RECEIVE
syscall solin_ipv4_configure, SOLIN_SYS_IPV4_CONFIGURE
syscall solin_ipv4_status, SOLIN_SYS_IPV4_STATUS
syscall solin_ipv4_ping, SOLIN_SYS_IPV4_PING
syscall socket, SOLIN_SYS_SOCKET
syscall bind, SOLIN_SYS_BIND
syscall sendto, SOLIN_SYS_SENDTO
syscall recvfrom, SOLIN_SYS_RECVFROM
syscall recvfrom_timeout, SOLIN_SYS_RECVFROM_TIMEOUT
syscall dhcp_client_pid, SOLIN_SYS_DHCP_CLIENT_PID
syscall listen, SOLIN_SYS_LISTEN
syscall accept, SOLIN_SYS_ACCEPT
syscall connect, SOLIN_SYS_CONNECT
syscall solin_service_call, SOLIN_SYS_SERVICE_CALL
syscall solin_service_control, SOLIN_SYS_SERVICE_CONTROL

.text
syscall gpu_stream, SOLIN_SYS_GPU_STREAM
syscall display_size, SOLIN_SYS_DISPLAY_SIZE
syscall display_present, SOLIN_SYS_DISPLAY_PRESENT
syscall display_frame, SOLIN_SYS_DISPLAY_FRAME
syscall gui_event_read, SOLIN_SYS_GUI_INPUT
syscall window_call, SOLIN_SYS_WINDOW
syscall pty_open, SOLIN_SYS_PTY_OPEN
syscall pty_resize, SOLIN_SYS_PTY_RESIZE
syscall pty_read, SOLIN_SYS_PTY_READ
syscall solin_audio_call, SOLIN_SYS_AUDIO
