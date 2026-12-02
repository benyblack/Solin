#ifndef SOLIN_H
#define SOLIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

uint64_t timer_ticks(void);
uint64_t timer_frequency(void);
uint64_t uptime_seconds(void);
void console_uint(uint64_t value);
uint32_t wall_seconds(void);
void memory_report(void);
void process_report(void);
bool process_kill(uint64_t pid);
bool process_step(void);
size_t process_memory_reserved(void);
void reboot(void);
void console_putc(char c);
void console_print(const char *text);
char console_getc(void);
void console_wait(void);
bool console_buffer_input(void);
bool console_buffer_ready(void);
bool console_input_ready(void);
size_t console_read_input(char *buffer, size_t capacity);
void console_rx_irq(bool enabled);
void poweroff(void);
void user_init(void);
uint64_t run_program(unsigned slot, bool background, unsigned argc,
                     const char *const argv[], int *status);
bool user_range(uintptr_t address, size_t bytes, bool writable);
void timer_arm(void);
void timer_stop(void);
void acknowledge_irq(void);
void shell_run(void);

#endif
