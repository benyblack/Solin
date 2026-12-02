#include "user_abi.h"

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
