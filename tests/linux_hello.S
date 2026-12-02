.global _start

.text
_start:
    mov x0, #1
    adr x1, message
    mov x2, #message_len
    mov x8, #64
    svc #0
    mov x0, #7
    mov x8, #93
    svc #0

.section .rodata
message:
    .ascii "Hello from Linux\n"
.set message_len, . - message
