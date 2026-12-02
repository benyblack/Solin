.global _start

.text
_start:
    // argc, argv[0], argv[1], argv terminator, then the environment.
    ldr x0, [sp]
    cmp x0, #2
    b.ne fail
    ldr x1, [sp, #16]
    ldrb w0, [x1]
    cmp w0, #'x'
    b.ne fail
    ldrb w0, [x1, #1]
    cbnz w0, fail
    ldr x0, [sp, #24]
    cbnz x0, fail
    add x1, sp, #32
skip_env:
    ldr x0, [x1], #8
    cbnz x0, skip_env

    // Find AT_PAGESZ after the environment terminator.
auxv:
    ldp x0, x2, [x1], #16
    cbz x0, fail
    cmp x0, #6
    b.ne auxv
    cmp x2, #1, lsl #12
    b.eq bss
    cmp x2, #4, lsl #12
    b.eq bss
    cmp x2, #16, lsl #12
    b.ne fail

bss:
    adrp x1, zeroed
    ldr x0, [x1, :lo12:zeroed]
    cbnz x0, fail
    mov x0, #42
    str x0, [x1, :lo12:zeroed]

    // Linux syscall results use negative errno values.
    mov x8, #4095
    svc #0
    cmn x0, #38                 // ENOSYS
    b.ne fail
    mov x0, #1
    mov x1, #0
    mov x2, #1
    mov x8, #64
    svc #0
    cmn x0, #14                 // EFAULT
    b.ne fail
    mov x0, #-1
    adr x1, payload
    mov x2, #1
    svc #0
    cmn x0, #9                  // EBADF
    b.ne fail

    // Write more than Solin's pipe can buffer, handling short writes.
    adr x19, payload
    mov x20, #8192
send:
    mov x0, #1
    mov x1, x19
    mov x2, x20
    svc #0
    cmp x0, #0
    b.le fail
    add x19, x19, x0
    subs x20, x20, x0
    b.ne send
    mov x0, #267                // the observed exit status is 11
    b finish
fail:
    mov x0, #1
finish:
    mov x8, #94                // exit_group
    svc #0

.section .rodata
payload:
    .fill 8192, 1, 'a'

.bss
.balign 8
zeroed:
    .space 8
