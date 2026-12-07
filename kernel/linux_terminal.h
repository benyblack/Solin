#ifndef SOLIN_LINUX_TERMINAL_H
#define SOLIN_LINUX_TERMINAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* AArch64 Linux TCGETS and TCSETS use the kernel's 19-byte c_cc array. */
struct linux_termios {
    uint32_t iflag, oflag, cflag, lflag;
    uint8_t line, cc[19];
};
_Static_assert(sizeof(struct linux_termios) == 36, "Linux termios ABI");

enum {
    LINUX_ISTRIP = 0x20, LINUX_INLCR = 0x40, LINUX_IGNCR = 0x80,
    LINUX_ICRNL = 0x100, LINUX_IXON = 0x400,
    LINUX_OPOST = 1, LINUX_ONLCR = 4,
    LINUX_ISIG = 1, LINUX_ICANON = 2, LINUX_ECHO = 8, LINUX_ECHOE = 0x10,
    LINUX_ECHOK = 0x20, LINUX_ECHONL = 0x40, LINUX_NOFLSH = 0x80,
    LINUX_TOSTOP = 0x100, LINUX_ECHOCTL = 0x200, LINUX_ECHOKE = 0x800, LINUX_IEXTEN = 0x8000,
    LINUX_VINTR = 0, LINUX_VQUIT = 1, LINUX_VERASE = 2, LINUX_VKILL = 3, LINUX_VEOF = 4,
    LINUX_VTIME = 5, LINUX_VMIN = 6, LINUX_VSUSP = 10,
};

struct linux_termios console_get_termios(void);
extern const struct linux_termios linux_default_termios;
void console_set_termios(const struct linux_termios *mode);
void console_flush_input(void);
void console_terminal_putc(char c);
bool console_has_termios(void);
bool console_linux_interrupts(void);
bool console_read_ready(size_t capacity);
bool console_poll_ready(void);

#endif
