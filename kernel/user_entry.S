.section .text, "ax"
.balign 2048
.global exception_vectors
exception_vectors:
    .macro vector target
    b \target
    .balign 128
    .endm
    .rept 8
    vector unexpected
    .endr
    vector user_sync          // Synchronous exception from AArch64 EL0
    .rept 7
    vector unexpected
    .endr

unexpected:
    wfi
    b unexpected

.global user_enter
user_enter:
    // Preserve the kernel caller's callee-saved registers on SP_EL1.
    sub sp, sp, #96
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    msr elr_el1, x0
    msr sp_el0, x1
    mov x0, #0x3c0            // EL0t, asynchronous exceptions masked
    msr spsr_el1, x0
    .irp reg,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30
    mov x\reg, xzr
    .endr
    eret

user_sync:
    // user_trap follows AAPCS. Save user registers a C call may clobber,
    // except x0 (the result); x19-x29 are preserved by the C callee.
    sub sp, sp, #160
    stp x1, x2, [sp, #0]
    stp x3, x4, [sp, #16]
    stp x5, x6, [sp, #32]
    stp x7, x8, [sp, #48]
    stp x9, x10, [sp, #64]
    stp x11, x12, [sp, #80]
    stp x13, x14, [sp, #96]
    stp x15, x16, [sp, #112]
    stp x17, x18, [sp, #128]
    str x30, [sp, #144]
    mrs x2, esr_el1
    mov x3, x8
    bl user_trap
    cbnz x1, user_done
    ldp x1, x2, [sp, #0]
    ldp x3, x4, [sp, #16]
    ldp x5, x6, [sp, #32]
    ldp x7, x8, [sp, #48]
    ldp x9, x10, [sp, #64]
    ldp x11, x12, [sp, #80]
    ldp x13, x14, [sp, #96]
    ldp x15, x16, [sp, #112]
    ldp x17, x18, [sp, #128]
    ldr x30, [sp, #144]
    add sp, sp, #160
    eret

user_done:
    add sp, sp, #160
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    add sp, sp, #96
    ret
