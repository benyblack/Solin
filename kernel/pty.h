#ifndef SOLIN_KERNEL_PTY_H
#define SOLIN_KERNEL_PTY_H

#include "linux_terminal.h"

struct pty;
enum { PTY_COUNT = 5 };

struct pty *pty_create(unsigned rows, unsigned columns);
struct pty *pty_create_linux(void);
struct pty *pty_find(uint64_t id);
struct pty *pty_find_number(unsigned number);
uint64_t pty_id(const struct pty *terminal);
unsigned pty_number(const struct pty *terminal);
bool pty_is_linux(const struct pty *terminal);
bool pty_master_open(const struct pty *terminal);
bool pty_locked(const struct pty *terminal);
void pty_set_locked(struct pty *terminal, bool locked);
void pty_open_slave(struct pty *terminal);
void pty_close(struct pty *terminal, bool master);
long pty_read_end(struct pty *terminal, bool master, void *buffer, size_t count);
long pty_write_end(struct pty *terminal, bool master, const void *buffer, size_t count);
unsigned pty_poll(const struct pty *terminal, bool master, bool foreground);
bool pty_timed_read(const struct pty *terminal);
bool pty_read_timed_out(const struct pty *terminal);
bool pty_output_pending(const struct pty *terminal);

uint64_t pty_session(const struct pty *terminal);
void pty_attach(struct pty *terminal, uint64_t session);
void pty_detach(struct pty *terminal);
uint64_t pty_foreground(const struct pty *terminal);
uint64_t pty_foreground_owner(const struct pty *terminal);
void pty_set_foreground(struct pty *terminal, uint64_t group, uint64_t owner);
void pty_native_input(struct pty *terminal);

struct linux_termios pty_get_termios(const struct pty *terminal);
void pty_set_termios(struct pty *terminal, const struct linux_termios *mode);
void pty_flush(struct pty *terminal, bool input, bool output);
void pty_get_size(const struct pty *terminal, uint16_t size[4]);
void pty_set_size(struct pty *terminal, const uint16_t size[4]);
void pty_get_permissions(const struct pty *terminal, unsigned *mode, uint32_t *uid, uint32_t *gid);
void pty_set_permissions(struct pty *terminal, unsigned mode, uint32_t uid, uint32_t gid);
unsigned pty_input_available(const struct pty *terminal, bool master);

/* Delivers a terminal-generated signal to the controlling foreground group. */
void process_pty_signal(uint64_t terminal, uint64_t group, unsigned signal);
void process_pty_hangup(struct pty *terminal);

#endif
