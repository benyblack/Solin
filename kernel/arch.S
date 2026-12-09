.text

.global arch_barrier
arch_barrier:
    dmb sy
    ret

.global arch_wait
arch_wait:
    dsb sy
    wfi
    ret

.global arch_timer_ticks
arch_timer_ticks:
    isb
    mrs x0, cntpct_el0
    ret

.global arch_timer_frequency
arch_timer_frequency:
    mrs x0, cntfrq_el0
    ret

.global arch_timer_arm
arch_timer_arm:
    mov x1, #1
    msr cntv_tval_el0, x0
    msr cntv_ctl_el0, x1
    isb
    ret

.global arch_timer_stop
arch_timer_stop:
    msr cntv_ctl_el0, xzr
    isb
    ret

.global arch_psci
arch_psci:
    hvc #0
    ret

.global arch_set_cpu_local
arch_set_cpu_local:
    .inst 0xd518d080  // msr tpidr_el1, x0
    ret

.global arch_cpu_local
arch_cpu_local:
    .inst 0xd538d080  // mrs x0, tpidr_el1
    ret

.global arch_lock
arch_lock:
    mov w1, #1
    .inst 0xd50320bf  // sevl
1:
    .inst 0xd503205f  // wfe
2:
    .inst 0x885ffc02  // ldaxr w2, [x0]
    cbnz w2, 1b
    .inst 0x88027c01  // stxr w2, w1, [x0]
    cbnz w2, 2b
    ret

.global arch_unlock
arch_unlock:
    .inst 0x889ffc1f  // stlr wzr, [x0]
    dsb ishst
    .inst 0xd503209f  // sev
    ret

.global arch_switch_tables
arch_switch_tables:
    dsb ishst
    msr ttbr0_el1, x0
    isb
.global arch_invalidate_translations
arch_invalidate_translations:
    dsb ishst
    tlbi vmalle1
    dsb ish
    isb
    ret

.global arch_configure_translation
arch_configure_translation:
    /* EL0 may use FP and SIMD. The exception vectors preserve this state. */
    mrs x3, cpacr_el1
    orr x3, x3, #0x300000
    msr cpacr_el1, x3
    msr vbar_el1, x0
    msr mair_el1, x1
    msr tcr_el1, x2
    mrs x0, sctlr_el1
    ret

.global arch_enable_translation
arch_enable_translation:
    msr sctlr_el1, x0
    isb
    ret

.global arch_clean_code
arch_clean_code:
    cbz x1, 2f
    .inst 0xd53b0022  // mrs x2, ctr_el0
    and x4, x2, #0x10000000  // IDC: instruction fetch is coherent with the data cache.
    cbnz x4, 2f
    .inst 0xd3504c42  // ubfx x2, x2, #16, #4 (DminLine)
    mov x3, #4
    .inst 0x9ac22063  // lsl x3, x3, x2
    add x1, x0, x1
    sub x2, x3, #1
    .inst 0x8a220000  // bic x0, x0, x2
1:
    .inst 0xd50b7b20  // dc cvau, x0
    add x0, x0, x3
    cmp x0, x1
    b.lo 1b
2:
    ret

.global arch_sync_instructions
arch_sync_instructions:
    dsb ish
    .inst 0xd508711f  // ic ialluis
    dsb ish
    isb
    ret

.global arch_exception_syndrome
arch_exception_syndrome:
    mrs x0, esr_el1
    ret

.global arch_instruction_features
arch_instruction_features:
    .inst 0xd5380602 // mrs x2, id_aa64isar0_el1
    .inst 0xd5380623 // mrs x3, id_aa64isar1_el1
    str x2, [x0]
    str x3, [x1]
    ret
