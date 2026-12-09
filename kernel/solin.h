#ifndef SOLIN_H
#define SOLIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Threads consume task slots while sharing these per-process resources. */
#define SOLIN_ADDRESS_SPACE_MAX 15
#define SOLIN_CPU_MAX 2

struct solin_memory_info;

uint64_t timer_ticks(void);
uint64_t timer_frequency(void);
uint64_t uptime_ticks(void);
uint64_t uptime_seconds(void);
uint64_t uptime_millis(void);
bool process_pid_alive(uint64_t pid);
bool process_is_service_manager(void);
void service_trial_finished(bool confirmed);
bool service_package_access(const char *restore_name);
bool process_uses_directory_tree(unsigned slot);
void console_uint(uint64_t value);
uint32_t wall_seconds(void);
void memory_info(struct solin_memory_info *info);
bool process_uses_directory(unsigned slot);
bool process_uses_executable(unsigned slot);
uint64_t process_current_pid(void);
uint32_t process_user_id(bool effective);
uint32_t process_group_id(bool effective);
bool process_in_group(uint32_t gid, bool effective);
bool process_mode_access(unsigned mode, uint32_t owner, uint32_t group,
                         unsigned mask, bool effective);
size_t process_memory_reserved(void);
void *user_display_backing(size_t bytes);
void reboot(void);
void console_putc(char c);
void console_print(const char *text);
void console_wait(void);
bool console_buffer_input(bool interruptible);
bool console_buffer_ready(void);
bool console_input_ready(void);
size_t console_read_input(char *buffer, size_t capacity);
void console_rx_irq(bool enabled);
void poweroff(void);
void user_init(void);
void process_boot(void);
void process_secondary(void);
unsigned process_cpu_count(void);
bool user_range(uintptr_t address, size_t bytes, bool writable);
void timer_stop(void);
void acknowledge_irq(void);
void interrupt_cpu(unsigned cpu);

#endif
