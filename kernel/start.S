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

.global arch_start_secondary
arch_start_secondary:
    dsb sy
    mov x3, x0          // PSCI context becomes CPU 1's x0
    ldr x0, =0xc4000003  // PSCI CPU_ON (64-bit)
    mov x1, #1          // QEMU virt CPU affinity
    ldr x2, =secondary_start
    hvc #0
    ret

.global secondary_start
secondary_start:
    msr daifset, #0xf
    mov sp, x0
    bl secondary_main
4:
    wfi
    b 4b
