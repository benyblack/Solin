.global _start

.equ SYS_DUP3, 24
.equ SYS_FCNTL, 25
.equ SYS_CLOSE, 57
.equ SYS_PIPE2, 59
.equ SYS_READ, 63
.equ SYS_WRITE, 64
.equ SYS_PSELECT6, 72
.equ SYS_EXIT_GROUP, 94
.equ SYS_RT_SIGACTION, 134
.equ SYS_RT_SIGPROCMASK, 135
.equ SYS_RT_SIGRETURN, 139
.equ SYS_CLONE, 220
.equ SYS_EXECVE, 221
.equ SYS_WAIT4, 260
.equ CLONE_VM, 0x100
.equ CLONE_VFORK, 0x4000
.equ SIGCHLD, 17
.equ SIGCHLD_BIT, 1 << (SIGCHLD - 1)
.equ SIGUSR1_BIT, 1 << (10 - 1)

.macro syscall number
    mov x8, #\number
    svc #0
.endm

.text
_start:
    ldr x0, [sp]
    cmp x0, #2
    b.eq after_exec
    ldr x23, [sp, #8]           // current executable, on Linux or Solin
    sub sp, sp, #64

    mov x0, x23                // failed copy-in leaves the calling image alive
    mov x1, #1
    mov x2, #0
    syscall SYS_EXECVE
    cmn x0, #14                // EFAULT
    b.ne fail

    mov x0, sp
    mov x1, #0
    syscall SYS_PIPE2
    cbnz x0, fail
    ldp w19, w20, [sp]          // data pipe
    add x0, sp, #8
    mov x1, #0
    syscall SYS_PIPE2
    cbnz x0, fail
    ldp w21, w22, [sp, #8]     // gate, ensures WNOHANG happens before exit
    mov w0, w20
    mov x1, #9
    mov x2, #0x80000           // O_CLOEXEC
    syscall SYS_DUP3
    cmp x0, #9
    b.ne fail

    mov x0, #SIGCHLD
    mov x1, #0
    syscall SYS_CLONE
    cmp x0, #0
    b.lt fail
    b.eq child

    mov x24, x0
    mov w0, w20
    syscall SYS_CLOSE
    cbnz x0, fail
    mov w0, w21
    syscall SYS_CLOSE
    cbnz x0, fail
    mov x0, #9
    syscall SYS_CLOSE
    cbnz x0, fail

    mov x0, x24
    add x1, sp, #16
    mov x2, #1                 // WNOHANG
    mov x3, #0
    syscall SYS_WAIT4
    cbnz x0, fail

    mov w0, w22
    adr x1, token
    mov x2, #1
    syscall SYS_WRITE
    cmp x0, #1
    b.ne fail
    mov w0, w22
    syscall SYS_CLOSE
    cbnz x0, fail

    mov x0, #1
    lsl x0, x0, x19
    str x0, [sp, #24]
    add w0, w19, #1
    add x1, sp, #24
    mov x2, #0
    mov x3, #0
    mov x4, #0
    mov x5, #0
    syscall SYS_PSELECT6
    cmp x0, #1                // child supplied data through the pipe
    b.ne fail
    ldr x0, [sp, #24]
    lsr x0, x0, x19
    cmp x0, #1
    b.ne fail

    mov w0, w19
    add x1, sp, #20
    mov x2, #1
    syscall SYS_READ
    cmp x0, #1
    b.ne fail
    ldrb w0, [sp, #20]
    cmp w0, #'x'
    b.ne fail
    mov w0, w19
    add x1, sp, #20
    mov x2, #1
    syscall SYS_READ
    cbnz x0, fail              // all writers have closed, so EOF

    mov x0, x24
    add x1, sp, #16
    mov x2, #0
    mov x3, #0
    syscall SYS_WAIT4
    cmp x0, x24
    b.ne fail
    ldr w0, [sp, #16]
    mov w1, #(42 << 8)        // normal exit status encoding
    cmp w0, w1
    b.ne fail

    adr x1, private_word
    ldrb w0, [x1]
    cbnz w0, fail              // parent retains its original memory
    bl vfork_checks
    bl signal_checks
    mov x0, #1
    adr x1, success
    mov x2, #success_len
    syscall SYS_WRITE
    cmp x0, #success_len
    b.ne fail
    mov x0, #0
    syscall SYS_EXIT_GROUP

child:
    adr x1, private_word
    mov w0, #1
    strb w0, [x1]
    mov w0, w19
    syscall SYS_CLOSE
    cbnz x0, fail
    mov w0, w22
    syscall SYS_CLOSE
    cbnz x0, fail
    mov w0, w21
    add x1, sp, #20
    mov x2, #1
    syscall SYS_READ
    cmp x0, #1
    b.ne fail
    mov w0, w21
    syscall SYS_CLOSE
    cbnz x0, fail

    mov w0, w20
    mov x1, #8                 // known writer that must survive exec
    mov x2, #0
    syscall SYS_DUP3
    cmp x0, #8
    b.ne fail

    mov x0, x23
    adr x3, child_arg
    stp x23, x3, [sp, #24]
    str xzr, [sp, #40]
    adr x3, environment
    stp x3, xzr, [sp, #48]
    add x1, sp, #24
    add x2, sp, #48
    syscall SYS_EXECVE
    b fail

after_exec:
    adr x1, private_word
    ldrb w0, [x1]
    cbnz w0, fail              // new image has fresh memory
    ldr x1, [sp, #16]          // argv[1]
    adr x2, child_arg
    bl check_string
    ldr x1, [sp, #32]          // envp[0]
    adr x2, environment
    bl check_string
    ldr x0, [sp, #40]
    cbnz x0, fail
    mov x0, #9
    mov x1, #1                 // F_GETFD
    syscall SYS_FCNTL
    cmn x0, #9                 // EBADF after close-on-exec
    b.ne fail
    mov x0, #8
    adr x1, token
    mov x2, #1
    syscall SYS_WRITE
    cmp x0, #1
    b.ne fail
    mov x0, #42
    syscall SYS_EXIT_GROUP

check_string:
    cbz x1, fail
    ldrb w3, [x1], #1
    ldrb w4, [x2], #1
    cmp w3, w4
    b.ne fail
    cbnz w3, check_string
    ret

vfork_checks:
    sub x22, sp, #128          // stack supplied explicitly by posix_spawn
    mov x0, #(CLONE_VM | CLONE_VFORK | SIGCHLD)
    mov x1, x22
    syscall SYS_CLONE
    cmp x0, #0
    b.lt fail
    b.eq vfork_child
    mov x24, x0
    adr x1, private_word
    ldrb w0, [x1]
    cmp w0, #37                // child updated shared memory before clone returned
    b.ne fail
    mov x0, x24
    add x1, sp, #16
    mov x2, #0                 // vfork releases memory before exit becomes waitable
    mov x3, #0
    syscall SYS_WAIT4
    cmp x0, x24
    b.ne fail
    ldr w0, [sp, #16]
    mov w1, #(37 << 8)
    cmp w0, w1
    b.ne fail
    ret

vfork_child:
    cmp sp, x22
    b.ne fail
    adr x1, private_word
    mov w0, #37
    strb w0, [x1]
    syscall SYS_EXIT_GROUP

signal_checks:
    mov x26, x30
    sub sp, sp, #16
    mov x0, #SIGCHLD
    adr x1, child_action
    mov x2, #0
    mov x3, #8
    syscall SYS_RT_SIGACTION
    cbnz x0, fail
    mov x0, #2                 // SIG_SETMASK
    adr x1, child_mask
    mov x2, #0
    syscall SYS_RT_SIGPROCMASK
    cbnz x0, fail
    bl child_exit
    mov x24, x0
    mov x1, #0
    mov x2, #0
    mov x3, #0
    syscall SYS_WAIT4
    cmp x0, x24
    b.ne fail
    adr x27, handled
    ldrb w0, [x27]
    cbnz w0, fail             // handler remains pending while masked

    mov x25, #35
    mov x0, #1                // SIG_UNBLOCK
    adr x1, child_mask
    mov x2, sp
    mov x3, #8
    syscall SYS_RT_SIGPROCMASK
    cbnz x0, fail
    cmp x25, #35              // sigreturn restored interrupted registers
    b.ne fail
    ldr x0, [sp]
    cmp x0, #SIGCHLD_BIT
    b.ne fail
    ldrb w0, [x27]
    cmp w0, #1
    b.ne fail
    mov x0, #2
    mov x1, #0
    mov x2, sp
    mov x3, #8
    syscall SYS_RT_SIGPROCMASK
    cbnz x0, fail
    ldr x0, [sp]
    cbnz x0, fail             // handler's added mask did not escape

    mov x0, #SIGCHLD
    adr x1, child_info_action
    mov x2, #0
    mov x3, #8
    syscall SYS_RT_SIGACTION
    cbnz x0, fail
    bl child_exit
    mov x24, x0
await_signal:
    ldrb w0, [x27]
    cmp w0, #2
    b.ne await_signal         // delivered asynchronously while parent runs
    adr x1, signaled_pid
    ldr w0, [x1]
    cmp w0, w24
    b.ne fail
    mov x0, #SIGCHLD
    adr x1, ignore_action
    mov x2, #0
    mov x3, #8
    syscall SYS_RT_SIGACTION
    cbnz x0, fail
    mov x0, x24
    mov x1, #0
    mov x2, #0
    mov x3, #0
    syscall SYS_WAIT4
    cmp x0, x24             // switching disposition leaves existing zombies
    b.ne fail
    bl child_exit
    mov x1, #0
    mov x2, #0
    mov x3, #0
    syscall SYS_WAIT4
    cmn x0, #10             // ECHILD, newly exited child was reaped
    b.ne fail
    add sp, sp, #16
    ret x26

child_exit:
    mov x0, #SIGCHLD
    mov x1, #0
    syscall SYS_CLONE
    cmp x0, #0
    b.lt fail
    b.ne 1f
    syscall SYS_EXIT_GROUP
1:
    ret

signal_info_handler:
    ldr w3, [x1]             // siginfo_t.si_signo
    cmp w3, #SIGCHLD
    b.ne fail
    ldr w3, [x1, #8]         // siginfo_t.si_code
    cmp w3, #1               // CLD_EXITED
    b.ne fail
    ldr w3, [x1, #24]        // siginfo_t.si_status
    cbnz w3, fail
    ldr x3, [x2, #440]       // ucontext_t.uc_mcontext.pc
    cbz x3, fail
    ldr w3, [x1, #16]        // siginfo_t.si_pid
    adr x4, signaled_pid
    str w3, [x4]
signal_handler:
    cmp x0, #SIGCHLD
    b.ne fail
    sub sp, sp, #16
    mov x0, #2
    mov x1, #0
    mov x2, sp
    mov x3, #8
    syscall SYS_RT_SIGPROCMASK
    cbnz x0, fail
    ldr x0, [sp]
    mov x1, #SIGCHLD_BIT
    orr x1, x1, #SIGUSR1_BIT
    cmp x0, x1
    b.ne fail
    add sp, sp, #16
    adr x1, handled
    ldrb w0, [x1]
    add w0, w0, #1
    strb w0, [x1]
    mov x25, #99
    ret

signal_restorer:
    syscall SYS_RT_SIGRETURN

fail:
    mov x0, #1
    syscall SYS_EXIT_GROUP

.section .rodata
token: .ascii "x"
child_arg: .asciz "child"
environment: .asciz "SOLIN_PROCESS_MARK=valid"
success: .ascii "Linux process checks passed.\n"
.equ success_len, . - success
.balign 8
child_mask: .quad SIGCHLD_BIT
child_action: .quad signal_handler, 0x14000000, signal_restorer, SIGUSR1_BIT
child_info_action: .quad signal_info_handler, 0x14000004, signal_restorer, SIGUSR1_BIT
ignore_action: .quad 1, 0, 0, 0

.bss
private_word: .space 1
handled: .space 1
.balign 4
signaled_pid: .space 4
