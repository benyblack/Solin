#include "user_abi.h"

.section .text.start, "ax"
.global _start
_start:
    bl main
    mov x8, #SOLIN_SYS_EXIT
    svc #0
    brk #0

.text
.global console_write
console_write:
    mov x8, #SOLIN_SYS_WRITE
    svc #0
    ret
