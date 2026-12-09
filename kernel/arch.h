#ifndef SOLIN_ARCH_H
#define SOLIN_ARCH_H

#include <stdint.h>

void arch_barrier(void);
void arch_wait(void);
uint64_t arch_timer_ticks(void);
uint64_t arch_timer_frequency(void);
void arch_timer_arm(uint64_t ticks);
void arch_timer_stop(void);
void arch_psci(uint64_t function);
long arch_start_secondary(uintptr_t stack_top);
void arch_set_cpu_local(void *local);
void *arch_cpu_local(void);
void arch_lock(unsigned *lock);
void arch_unlock(unsigned *lock);
void arch_invalidate_translations(void);
void arch_switch_tables(const void *root);
uint64_t arch_configure_translation(const void *vectors, uint64_t mair, uint64_t tcr);
void arch_enable_translation(uint64_t control);
void arch_sync_instructions(void);
void arch_clean_code(uintptr_t start, uint64_t bytes);
uint64_t arch_exception_syndrome(void);
void arch_instruction_features(uint64_t *isar0, uint64_t *isar1);

#endif
