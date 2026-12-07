#include "pty.h"
#include "fd.h"
#include "fd_abi.h"
#include "linux_abi.h"
#include "solin.h"
#include <string.h>

enum { INPUT_BYTES = 4096, OUTPUT_BYTES = 8192, INPUT_EOF = 256 };

struct pty {
    uint64_t id, session, group, owner;
    uint64_t read_deadline;
    unsigned slaves, permissions;
    uint32_t uid, gid;
    bool master, unix98, locked, slave_used;
    struct linux_termios mode;
    uint16_t size[4];
    unsigned input_head, input_count, complete;
    unsigned output_head, output_count;
    uint16_t input[INPUT_BYTES];
    unsigned char output[OUTPUT_BYTES];
};

static struct pty terminals[PTY_COUNT];
static uint64_t next_id = 1;

static struct pty *create_pty(unsigned rows, unsigned columns, bool unix98)
{
    for (unsigned i = 0; i < PTY_COUNT; ++i) {
        struct pty *terminal = &terminals[i];
        if (terminal->master || terminal->slaves)
            continue;
        memset(terminal, 0, sizeof(*terminal));
        terminal->id = next_id++;
        terminal->master = true;
        terminal->unix98 = unix98;
        terminal->locked = unix98;
        terminal->permissions = 0620;
        terminal->gid = 5;
        terminal->mode = linux_default_termios;
        terminal->size[0] = rows;
        terminal->size[1] = columns;
        return terminal;
    }
    return NULL;
}

struct pty *pty_create(unsigned rows, unsigned columns)
{
    return create_pty(rows, columns, false);
}

struct pty *pty_create_linux(void)
{
    return create_pty(0, 0, true);
}

struct pty *pty_find(uint64_t id)
{
    if (!id)
        return NULL;
    for (unsigned i = 0; i < PTY_COUNT; ++i)
        if (terminals[i].id == id && (terminals[i].master || terminals[i].slaves))
            return &terminals[i];
    return NULL;
}

uint64_t pty_id(const struct pty *terminal) { return terminal ? terminal->id : 0; }
unsigned pty_number(const struct pty *terminal) { return terminal - terminals; }
bool pty_is_linux(const struct pty *terminal) { return terminal && terminal->unix98; }
bool pty_master_open(const struct pty *terminal) { return terminal && terminal->master; }
bool pty_locked(const struct pty *terminal) { return terminal->locked; }
void pty_set_locked(struct pty *terminal, bool locked) { terminal->locked = locked; }
uint64_t pty_session(const struct pty *terminal) { return terminal->session; }
uint64_t pty_foreground(const struct pty *terminal) { return terminal->group; }
uint64_t pty_foreground_owner(const struct pty *terminal) { return terminal->owner; }

struct pty *pty_find_number(unsigned number)
{
    if (number >= PTY_COUNT || !terminals[number].unix98 || !terminals[number].master)
        return NULL;
    return &terminals[number];
}

void pty_open_slave(struct pty *terminal)
{
    ++terminal->slaves;
    terminal->slave_used = true;
}

void pty_close(struct pty *terminal, bool master)
{
    if (master) {
        terminal->master = false;
        if (terminal->unix98) {
            pty_flush(terminal, true, true);
            process_pty_hangup(terminal);
        }
    } else {
        --terminal->slaves;
    }
}

void pty_attach(struct pty *terminal, uint64_t session)
{
    terminal->session = session;
    pty_set_foreground(terminal, session, session);
}

void pty_detach(struct pty *terminal)
{
    terminal->session = 0;
    pty_set_foreground(terminal, 0, 0);
}

void pty_set_foreground(struct pty *terminal, uint64_t group, uint64_t owner)
{
    terminal->group = group;
    terminal->owner = owner;
}

void pty_get_permissions(const struct pty *terminal, unsigned *mode, uint32_t *uid, uint32_t *gid)
{
    *mode = terminal->permissions;
    *uid = terminal->uid;
    *gid = terminal->gid;
}

void pty_set_permissions(struct pty *terminal, unsigned mode, uint32_t uid, uint32_t gid)
{
    if (mode != UINT32_MAX)
        terminal->permissions = mode & 07777;
    if (uid != UINT32_MAX)
        terminal->uid = uid;
    if (gid != UINT32_MAX)
        terminal->gid = gid;
}

unsigned pty_input_available(const struct pty *terminal, bool master)
{
    if (master)
        return terminal->output_count;
    unsigned available = 0;
    for (unsigned i = 0; i < terminal->complete; ++i)
        if (terminal->input[(terminal->input_head + i) % INPUT_BYTES] != INPUT_EOF)
            ++available;
    return available;
}

struct linux_termios pty_get_termios(const struct pty *terminal) { return terminal->mode; }

void pty_set_termios(struct pty *terminal, const struct linux_termios *mode)
{
    terminal->mode = *mode;
    terminal->read_deadline = 0;
    if (!(mode->lflag & LINUX_ICANON))
        terminal->complete = terminal->input_count;
}

void pty_native_input(struct pty *terminal)
{
    struct linux_termios mode = linux_default_termios;
    mode.lflag = 0; /* The native interactive shell echoes and edits its own line. */
    pty_set_termios(terminal, &mode);
}

void pty_flush(struct pty *terminal, bool input, bool output)
{
    if (input) {
        terminal->input_count = terminal->complete = 0;
        terminal->read_deadline = 0;
    }
    if (output)
        terminal->output_count = 0;
}

void pty_get_size(const struct pty *terminal, uint16_t size[4])
{
    memcpy(size, terminal->size, sizeof(terminal->size));
}

void pty_set_size(struct pty *terminal, const uint16_t size[4])
{
    for (unsigned i = 0; i < 4; ++i)
        if (terminal->size[i] != size[i]) {
            memcpy(terminal->size, size, sizeof(terminal->size));
            process_pty_signal(terminal->id, terminal->group, 28); /* SIGWINCH */
            break;
        }
}

static void push_output(struct pty *terminal, unsigned char c)
{
    unsigned tail = (terminal->output_head + terminal->output_count) % OUTPUT_BYTES;
    terminal->output[tail] = c;
    ++terminal->output_count;
}

static bool output_byte(struct pty *terminal, unsigned char c)
{
    bool crlf = c == '\n' && (terminal->mode.oflag & (LINUX_OPOST | LINUX_ONLCR)) ==
                             (LINUX_OPOST | LINUX_ONLCR);
    if (OUTPUT_BYTES - terminal->output_count < 1u + crlf)
        return false;
    if (crlf)
        push_output(terminal, '\r');
    push_output(terminal, c);
    return true;
}

static void echo_byte(struct pty *terminal, unsigned char c)
{
    if ((terminal->mode.lflag & LINUX_ECHOCTL) && (c < 32 || c == 127) && c != '\n' && c != '\t') {
        if (OUTPUT_BYTES - terminal->output_count >= 2) {
            push_output(terminal, '^');
            push_output(terminal, c == 127 ? '?' : '@' + c);
        }
    } else {
        output_byte(terminal, c);
    }
}

static bool control(const struct pty *terminal, unsigned char c, unsigned index)
{
    return terminal->mode.cc[index] && terminal->mode.cc[index] == c;
}

static uint64_t input_timeout(const struct pty *terminal)
{
    return timer_ticks() + timer_frequency() * terminal->mode.cc[LINUX_VTIME] / 10;
}

static bool input_byte(struct pty *terminal, unsigned char c)
{
    const struct linux_termios *mode = &terminal->mode;
    if (mode->iflag & LINUX_ISTRIP)
        c &= 127;
    if (c == '\r') {
        if (mode->iflag & LINUX_IGNCR)
            return true;
        if (mode->iflag & LINUX_ICRNL)
            c = '\n';
    } else if (c == '\n' && (mode->iflag & LINUX_INLCR)) {
        c = '\r';
    }

    bool echo = mode->lflag & LINUX_ECHO;
    unsigned signal = 0;
    if (mode->lflag & LINUX_ISIG) {
        if (control(terminal, c, LINUX_VINTR))
            signal = 2; /* SIGINT */
        else if (terminal->unix98 && control(terminal, c, LINUX_VQUIT))
            signal = 3; /* SIGQUIT */
        else if (terminal->unix98 && control(terminal, c, LINUX_VSUSP))
            signal = 20; /* SIGTSTP */
    }
    if (signal) {
        if (!(mode->lflag & LINUX_NOFLSH))
            pty_flush(terminal, true, true);
        if (echo) {
            echo_byte(terminal, c);
            output_byte(terminal, '\n');
        }
        process_pty_signal(terminal->id, terminal->group, signal);
        return true;
    }

    bool canonical = mode->lflag & LINUX_ICANON;
    if (canonical && (control(terminal, c, LINUX_VERASE) || control(terminal, c, LINUX_VKILL))) {
        bool kill = control(terminal, c, LINUX_VKILL);
        while (terminal->input_count > terminal->complete) {
            --terminal->input_count;
            if (echo && (mode->lflag & LINUX_ECHOE) && OUTPUT_BYTES - terminal->output_count >= 3) {
                push_output(terminal, '\b');
                push_output(terminal, ' ');
                push_output(terminal, '\b');
            }
            if (!kill)
                break;
        }
        return true;
    }

    bool eof = canonical && control(terminal, c, LINUX_VEOF);
    bool line_end = eof || c == '\n';
    /* Keep space for a canonical delimiter. Ignore an overlong line's excess. */
    if (canonical && !line_end && terminal->input_count == INPUT_BYTES - 1 &&
        terminal->complete < terminal->input_count)
        return true;
    if (terminal->input_count == INPUT_BYTES)
        return false;
    unsigned tail = (terminal->input_head + terminal->input_count) % INPUT_BYTES;
    terminal->input[tail] = eof ? INPUT_EOF : c;
    ++terminal->input_count;
    if (!canonical || line_end)
        terminal->complete = terminal->input_count;
    if (!eof && (echo || (c == '\n' && (mode->lflag & LINUX_ECHONL))))
        echo_byte(terminal, c);
    if (!canonical && mode->cc[LINUX_VMIN] && mode->cc[LINUX_VTIME])
        terminal->read_deadline = input_timeout(terminal);
    return true;
}

static long read_output(struct pty *terminal, void *buffer, size_t count)
{
    if (!terminal->output_count) {
        if (terminal->slaves || (terminal->unix98 && !terminal->slave_used))
            return SOLIN_FD_BLOCKED;
        return terminal->unix98 ? FD_PTY_IO_ERROR : 0;
    }
    if (count > terminal->output_count)
        count = terminal->output_count;
    size_t first = OUTPUT_BYTES - terminal->output_head;
    if (first > count)
        first = count;
    memcpy(buffer, terminal->output + terminal->output_head, first);
    memcpy((unsigned char *)buffer + first, terminal->output, count - first);
    terminal->output_head = (terminal->output_head + count) % OUTPUT_BYTES;
    terminal->output_count -= count;
    return count;
}

static long read_input(struct pty *terminal, void *buffer, size_t count)
{
    const struct linux_termios *mode = &terminal->mode;
    bool canonical = mode->lflag & LINUX_ICANON;
    unsigned minimum = mode->cc[LINUX_VMIN];
    if (minimum > count)
        minimum = count;

    if (!terminal->master && !terminal->complete)
        return 0;
    if (canonical) {
        if (!terminal->complete)
            return SOLIN_FD_BLOCKED;
    } else {
        if (!minimum && mode->cc[LINUX_VTIME] && !terminal->complete && !terminal->read_deadline)
            terminal->read_deadline = input_timeout(terminal);
        bool timed_out = terminal->read_deadline && timer_ticks() >= terminal->read_deadline;
        if (terminal->master && !timed_out &&
            (terminal->complete < minimum || (!terminal->complete && mode->cc[LINUX_VTIME])))
            return SOLIN_FD_BLOCKED;
    }

    size_t length = 0;
    while (length < count && terminal->complete) {
        unsigned c = terminal->input[terminal->input_head];
        terminal->input_head = (terminal->input_head + 1) % INPUT_BYTES;
        --terminal->input_count;
        --terminal->complete;
        if (c == INPUT_EOF)
            break;
        ((unsigned char *)buffer)[length++] = c;
        if (canonical && c == '\n')
            break;
    }
    if (!terminal->input_count)
        terminal->read_deadline = 0;
    return length;
}

long pty_read_end(struct pty *terminal, bool master, void *buffer, size_t count)
{
    return master ? read_output(terminal, buffer, count) : read_input(terminal, buffer, count);
}

long pty_write_end(struct pty *terminal, bool master, const void *buffer, size_t count)
{
    if (master ? !terminal->slaves && (!terminal->unix98 || terminal->slave_used) : !terminal->master)
        return terminal->unix98 ? FD_PTY_IO_ERROR : SOLIN_FD_BROKEN_PIPE;
    const unsigned char *bytes = buffer;
    size_t length = 0;
    while (length < count && (master ? input_byte(terminal, bytes[length])
                                     : output_byte(terminal, bytes[length])))
        ++length;
    return length ? (long)length : SOLIN_FD_BLOCKED;
}

bool pty_timed_read(const struct pty *terminal)
{
    return terminal && terminal->read_deadline;
}

bool pty_read_timed_out(const struct pty *terminal)
{
    return pty_timed_read(terminal) && timer_ticks() >= terminal->read_deadline;
}

bool pty_output_pending(const struct pty *terminal)
{
    return terminal && terminal->master && terminal->output_count != 0;
}

unsigned pty_poll(const struct pty *terminal, bool master, bool foreground)
{
    unsigned events = 0;
    if (master ? terminal->output_count != 0 : foreground && terminal->complete != 0)
        events |= LINUX_POLLIN | LINUX_POLLRDNORM;
    if (master ? terminal->input_count < INPUT_BYTES : OUTPUT_BYTES - terminal->output_count >= 2)
        events |= LINUX_POLLOUT | LINUX_POLLWRNORM;
    if (master ? !terminal->slaves && (!terminal->unix98 || terminal->slave_used) : !terminal->master)
        return (events & (LINUX_POLLIN | LINUX_POLLRDNORM)) | LINUX_POLLHUP;
    return events;
}
