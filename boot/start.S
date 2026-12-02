.section .text.boot, "ax"
.global _start
_start:
    msr daifset, #0xf
    ldr x0, =__stack_top
    mov sp, x0
    ldr x0, =__bss_start
    ldr x1, =__bss_end
1:
    cmp x0, x1
    b.hs 2f
    str xzr, [x0], #8
    b 1b
2:
    bl boot_main
3:
    wfi
    b 3b

.global boot_jump
.type boot_jump, %function
boot_jump:
    mov x3, x0
    mov x0, x1
    mov x1, x2
    dsb sy
    ic iallu
    dsb sy
    isb
    br x3

.global timer_ticks
.type timer_ticks, %function
timer_ticks:
    isb
    mrs x0, cntpct_el0
    ret

.global timer_frequency
.type timer_frequency, %function
timer_frequency:
    mrs x0, cntfrq_el0
    ret
