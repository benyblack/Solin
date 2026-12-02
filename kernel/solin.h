#ifndef SOLIN_H
#define SOLIN_H

#include <stdint.h>

uint64_t timer_ticks(void);
uint64_t timer_frequency(void);
uint64_t uptime_seconds(void);
void console_uint(uint64_t value);
uint32_t wall_seconds(void);
void memory_report(void);
void process_report(void);
void reboot(void);
void console_putc(char c);
void console_print(const char *text);
char console_getc(void);
void poweroff(void);
void user_init(void);
void run_program(unsigned slot);
void shell_run(void);

#endif
