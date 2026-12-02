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
    /* The Solin ABI uses integer registers. Trap EL0 SIMD/FP access. */
    mrs x3, cpacr_el1
    and x3, x3, #0xffffffffffcfffff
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

.global arch_sync_instructions
arch_sync_instructions:
    dsb ish
    ic iallu
    dsb ish
    isb
    ret

.global arch_exception_syndrome
arch_exception_syndrome:
    mrs x0, esr_el1
    ret
