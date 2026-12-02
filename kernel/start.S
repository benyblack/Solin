.section .text.boot, "ax"
.global _start
_start:
    msr daifset, #0xf
    ldr x2, =__stack_top
    mov sp, x2
    ldr x2, =__bss_start
    ldr x3, =__bss_end
1:
    cmp x2, x3
    b.hs 2f
    str xzr, [x2], #8
    b 1b
2:
    bl kernel_main
3:
    wfi
    b 3b
