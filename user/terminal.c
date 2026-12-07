#include "window.h"
#include "desktop_font.h"
#include <string.h>

enum {
    COLS = 80, ROWS = 24, CELL_WIDTH = 6, CELL_HEIGHT = 11,
    LEFT = 8, TOP = 7, WIDTH = 496, HEIGHT = 278, PARAMS = 16,
    BOLD = 1, INVERSE = 2, UNDERLINE = 4,
};
enum parser_state { TEXT, ESCAPE, CSI, OSC, OSC_ESCAPE, CHARSET, ESC_INTERMEDIATE };

static const unsigned palette[] = {
    0x141920, 0xcb5559, 0x8bc97d, 0xdabd73, 0x7d9de2, 0xbe86cc, 0x77bcbf, 0xd6e0e9,
    0x566270, 0xff7479, 0xa2e392, 0xffda88, 0x9ab8ff, 0xdda6ec, 0x99dbdc, 0xf2f6fa,
};
enum { DEFAULT_FG = 0xd6e0e9, DEFAULT_BG = 0x141920 };

struct cell {
    unsigned fg, bg;
    unsigned char ch, flags;
};

struct cursor {
    unsigned x, y;
    bool wrap;
    struct cell pen;
};

struct screen {
    struct cell cells[ROWS][COLS];
    struct cursor cursor, saved;
};

static struct screen primary, alternate;
static struct screen *screen = &primary;
static struct cursor primary_cursor;
static unsigned scroll_top, scroll_bottom = ROWS - 1;
static bool application_keys, focused, cursor_visible = true, auto_wrap = true, dirty;
static bool line_drawing;
static unsigned last_character = ' ';
static enum parser_state state;
static unsigned params[PARAMS], parameter, prefix;
static unsigned utf8_value, utf8_remaining;
static unsigned *pixels;

static struct cell default_pen(void)
{
    return (struct cell){.fg = DEFAULT_FG, .bg = DEFAULT_BG, .ch = ' '};
}

static unsigned smaller(unsigned a, unsigned b)
{
    return a < b ? a : b;
}

static void clear_cells(unsigned first, unsigned end)
{
    struct cell blank = screen->cursor.pen;
    blank.ch = ' ';
    blank.flags &= INVERSE;
    for (unsigned i = first; i < end; ++i)
        screen->cells[i / COLS][i % COLS] = blank;
    dirty = true;
}

static void reset_screen(void)
{
    screen->cursor = (struct cursor){.pen = default_pen()};
    screen->saved = screen->cursor;
    clear_cells(0, ROWS * COLS);
}

static void scroll(unsigned top, unsigned bottom, unsigned amount, bool down)
{
    unsigned count = bottom - top + 1;
    amount = smaller(amount, count);
    size_t bytes = (count - amount) * sizeof(screen->cells[0]);
    if (down) {
        if (bytes)
            memmove(screen->cells[top + amount], screen->cells[top], bytes);
        clear_cells(top * COLS, (top + amount) * COLS);
    } else {
        if (bytes)
            memmove(screen->cells[top], screen->cells[top + amount], bytes);
        clear_cells((bottom + 1 - amount) * COLS, (bottom + 1) * COLS);
    }
}

static void index_line(bool reverse)
{
    struct cursor *c = &screen->cursor;
    if (c->y == (reverse ? scroll_top : scroll_bottom))
        scroll(scroll_top, scroll_bottom, 1, reverse);
    else if (reverse ? c->y > 0 : c->y + 1 < ROWS)
        c->y = reverse ? c->y - 1 : c->y + 1;
    c->wrap = false;
}

static void put_character(unsigned ch)
{
    struct cursor *c = &screen->cursor;
    if (c->wrap && auto_wrap) {
        c->x = 0;
        index_line(false);
    }
    struct cell cell = c->pen;
    cell.ch = ch;
    screen->cells[c->y][c->x] = cell;
    if (c->x + 1 < COLS)
        ++c->x;
    else
        c->wrap = true;
    last_character = ch;
    dirty = true;
}

static void move_cursor(unsigned x, unsigned y)
{
    screen->cursor.x = smaller(x, COLS - 1);
    screen->cursor.y = smaller(y, ROWS - 1);
    screen->cursor.wrap = false;
}

static unsigned indexed_color(unsigned n)
{
    if (n < 16)
        return palette[n];
    if (n < 232) {
        static const unsigned shades[] = {0, 95, 135, 175, 215, 255};
        n -= 16;
        return (shades[n / 36] << 16) | (shades[n / 6 % 6] << 8) | shades[n % 6];
    }
    unsigned gray = 8 + smaller(n - 232, 23) * 10;
    return (gray << 16) | (gray << 8) | gray;
}

static void style(void)
{
    struct cell *pen = &screen->cursor.pen;
    for (unsigned i = 0; i <= parameter; ++i) {
        unsigned n = params[i];
        if (!n)
            *pen = default_pen();
        else if (n == 1)
            pen->flags |= BOLD;
        else if (n == 4)
            pen->flags |= UNDERLINE;
        else if (n == 7)
            pen->flags |= INVERSE;
        else if (n == 22)
            pen->flags &= ~BOLD;
        else if (n == 24)
            pen->flags &= ~UNDERLINE;
        else if (n == 27)
            pen->flags &= ~INVERSE;
        else if (n >= 30 && n <= 37)
            pen->fg = palette[n - 30];
        else if (n >= 40 && n <= 47)
            pen->bg = palette[n - 40];
        else if (n >= 90 && n <= 97)
            pen->fg = palette[n - 82];
        else if (n >= 100 && n <= 107)
            pen->bg = palette[n - 92];
        else if (n == 39)
            pen->fg = DEFAULT_FG;
        else if (n == 49)
            pen->bg = DEFAULT_BG;
        else if ((n == 38 || n == 48) && i + 2 <= parameter) {
            unsigned *color = n == 38 ? &pen->fg : &pen->bg;
            if (params[i + 1] == 5) {
                *color = indexed_color(params[i + 2]);
                i += 2;
            } else if (params[i + 1] == 2 && i + 4 <= parameter) {
                *color = (smaller(params[i + 2], 255) << 16) |
                         (smaller(params[i + 3], 255) << 8) | smaller(params[i + 4], 255);
                i += 4;
            }
        }
    }
}

static void private_mode(bool enable)
{
    for (unsigned i = 0; i <= parameter; ++i) {
        switch (params[i]) {
        case 1: application_keys = enable; break;
        case 7: auto_wrap = enable; break;
        case 25: cursor_visible = enable; break;
        case 47:
        case 1047:
        case 1049:
            if (enable && screen == &primary) {
                primary_cursor = primary.cursor;
                screen = &alternate;
                reset_screen();
            } else if (!enable && screen == &alternate) {
                screen = &primary;
                primary.cursor = primary_cursor;
            }
            scroll_top = 0;
            scroll_bottom = ROWS - 1;
            break;
        }
    }
}

static void ansi_command(unsigned byte)
{
    struct cursor *c = &screen->cursor;
    unsigned x = c->x, y = c->y, index = y * COLS + x;
    unsigned n = params[0] ? params[0] : 1;
    unsigned m = params[1] ? params[1] : 1;
    if (prefix) {
        if (prefix == '?' && (byte == 'h' || byte == 'l'))
            private_mode(byte == 'h');
        dirty = true;
        return;
    }
    switch (byte) {
    case 'A': move_cursor(x, y - smaller(y, n)); break;
    case 'B': case 'e': move_cursor(x, y + n); break;
    case 'C': case 'a': move_cursor(x + n, y); break;
    case 'D': move_cursor(x - smaller(x, n), y); break;
    case 'E': move_cursor(0, y + n); break;
    case 'F': move_cursor(0, y - smaller(y, n)); break;
    case 'G': case '`': move_cursor(n - 1, y); break;
    case 'H': case 'f': move_cursor(m - 1, n - 1); break;
    case 'd': move_cursor(x, n - 1); break;
    case 'J':
        if (params[0] == 0)
            clear_cells(index, ROWS * COLS);
        else if (params[0] == 1)
            clear_cells(0, index + 1);
        else if (params[0] == 2 || params[0] == 3)
            clear_cells(0, ROWS * COLS);
        break;
    case 'K':
        if (params[0] == 0)
            clear_cells(index, (y + 1) * COLS);
        else if (params[0] == 1)
            clear_cells(y * COLS, index + 1);
        else if (params[0] == 2)
            clear_cells(y * COLS, (y + 1) * COLS);
        break;
    case 'X':
        clear_cells(index, index + smaller(n, COLS - x));
        break;
    case '@':
    case 'P': {
        n = smaller(n, COLS - x);
        unsigned remaining = COLS - x - n;
        struct cell *row = screen->cells[y];
        if (byte == '@') {
            memmove(&row[x + n], &row[x], remaining * sizeof(*row));
            clear_cells(index, index + n);
        } else {
            memmove(&row[x], &row[x + n], remaining * sizeof(*row));
            clear_cells((y + 1) * COLS - n, (y + 1) * COLS);
        }
        break;
    }
    case 'L': case 'M':
        if (y >= scroll_top && y <= scroll_bottom)
            scroll(y, scroll_bottom, n, byte == 'L');
        break;
    case 'S': case 'T':
        scroll(scroll_top, scroll_bottom, n, byte == 'T');
        break;
    case 'b':
        n = smaller(n, ROWS * COLS);
        while (n--)
            put_character(last_character);
        break;
    case 'r':
        m = params[1] ? params[1] : ROWS;
        if (n < m && m <= ROWS) {
            scroll_top = n - 1;
            scroll_bottom = m - 1;
            move_cursor(0, 0);
        }
        break;
    case 'm': style(); break;
    case 's': screen->saved = *c; break;
    case 'u': *c = screen->saved; break;
    }
    dirty = true;
}

static unsigned unicode_glyph(unsigned value)
{
    if (value == 0x2500 || value == 0x2501)
        return '-';
    if (value == 0x2502 || value == 0x2503)
        return '|';
    if (value >= 0x2500 && value <= 0x257f)
        return '+';
    if (value >= 0x2580 && value <= 0x259f)
        return '#';
    return '?';
}

static void terminal_byte(unsigned byte)
{
    if (state == OSC || state == OSC_ESCAPE) {
        if (byte == '\a' || (state == OSC_ESCAPE && byte == '\\'))
            state = TEXT;
        else
            state = byte == 27 ? OSC_ESCAPE : OSC;
        return;
    }
    if (byte == 27) {
        utf8_remaining = 0;
        state = ESCAPE;
        return;
    }
    if (state == CSI) {
        if (byte >= '0' && byte <= '9') {
            if (params[parameter] < 1000)
                params[parameter] = params[parameter] * 10 + byte - '0';
        } else if (byte == ';' || byte == ':') {
            if (parameter + 1 < PARAMS)
                ++parameter;
        } else if (byte >= '<' && byte <= '?') {
            prefix = byte;
        } else if (byte >= 0x40 && byte <= 0x7e) {
            ansi_command(byte);
            state = TEXT;
        }
        return;
    }
    if (state == CHARSET) {
        line_drawing = byte == '0';
        state = TEXT;
        return;
    }
    if (state == ESC_INTERMEDIATE) {
        state = TEXT;
        return;
    }
    if (state == ESCAPE) {
        state = TEXT;
        switch (byte) {
        case '[':
            state = CSI;
            parameter = prefix = 0;
            memset(params, 0, sizeof(params));
            break;
        case ']': state = OSC; break;
        case '(': case ')': state = CHARSET; break;
        case '#': case '%': state = ESC_INTERMEDIATE; break;
        case '7': screen->saved = screen->cursor; break;
        case '8': screen->cursor = screen->saved; break;
        case 'D': index_line(false); break;
        case 'E': move_cursor(0, screen->cursor.y); index_line(false); break;
        case 'M': index_line(true); break;
        case 'c':
            scroll_top = 0;
            scroll_bottom = ROWS - 1;
            line_drawing = application_keys = false;
            auto_wrap = cursor_visible = true;
            reset_screen();
            break;
        }
        dirty = true;
        return;
    }

    struct cursor *c = &screen->cursor;
    if (byte < 32 || byte == 127) {
        utf8_remaining = 0;
        switch (byte) {
        case '\r': move_cursor(0, c->y); break;
        case '\n': case '\v': case '\f': index_line(false); break;
        case '\b': move_cursor(c->x - (c->x && !c->wrap), c->y); break;
        case '\t': move_cursor((c->x + 8) & ~7u, c->y); break;
        }
        dirty = true;
    } else if (byte < 127) {
        utf8_remaining = 0;
        if (line_drawing && byte >= 'j' && byte <= 'x')
            byte = byte == 'q' ? '-' : byte == 'x' ? '|' : '+';
        put_character(byte);
    } else if (byte >= 0xc2 && byte <= 0xf4) {
        utf8_remaining = byte < 0xe0 ? 1 : byte < 0xf0 ? 2 : 3;
        utf8_value = byte & (0x7f >> (utf8_remaining + 1));
    } else if (utf8_remaining && (byte & 0xc0) == 0x80) {
        utf8_value = (utf8_value << 6) | (byte & 0x3f);
        if (!--utf8_remaining)
            put_character(unicode_glyph(utf8_value));
    } else {
        utf8_remaining = 0;
        put_character('?');
    }
}

static void display(unsigned window)
{
    for (unsigned i = 0; i < WIDTH * HEIGHT; ++i)
        pixels[i] = DEFAULT_BG;
    for (unsigned row = 0; row < ROWS; ++row) {
        for (unsigned col = 0; col < COLS; ++col) {
            struct cell cell = screen->cells[row][col];
            unsigned fg = cell.fg, bg = cell.bg;
            if ((cell.flags & BOLD) && fg == DEFAULT_FG)
                fg = palette[15];
            if (cell.flags & INVERSE) {
                unsigned swap = fg;
                fg = bg;
                bg = swap;
            }
            bool cursor = focused && cursor_visible && row == screen->cursor.y && col == screen->cursor.x;
            const unsigned char *glyph = desktop_font[cell.ch - ' '];
            unsigned origin = (TOP + row * CELL_HEIGHT) * WIDTH + LEFT + col * CELL_WIDTH;
            for (unsigned y = 0; y < CELL_HEIGHT; ++y) {
                unsigned bits = y && y <= GLYPH_HEIGHT ? glyph[y - 1] : 0;
                for (unsigned x = 0; x < CELL_WIDTH; ++x) {
                    bool ink = x < GLYPH_WIDTH && (bits & (1u << (GLYPH_WIDTH - 1 - x)));
                    if ((cursor || (cell.flags & UNDERLINE)) && y == CELL_HEIGHT - 2)
                        ink = true;
                    pixels[origin + y * WIDTH + x] = ink ? fg : bg;
                }
            }
        }
    }
    window_present(window, 0, 0, WIDTH, HEIGHT, pixels, WIDTH, true);
    dirty = false;
}

static unsigned key_bytes(unsigned key, char bytes[4])
{
    if (key == SOLIN_GUI_ESCAPE)
        key = 27;
    if (key < 128) {
        bytes[0] = key == 127 || key == 8 ? 127 : key;
        return key != 0;
    }
    bytes[0] = 27;
    bytes[1] = application_keys ? 'O' : '[';
    switch (key) {
    case SOLIN_GUI_UP: bytes[2] = 'A'; break;
    case SOLIN_GUI_DOWN: bytes[2] = 'B'; break;
    case SOLIN_GUI_RIGHT: bytes[2] = 'C'; break;
    case SOLIN_GUI_LEFT: bytes[2] = 'D'; break;
    case SOLIN_GUI_HOME: bytes[2] = 'H'; break;
    case SOLIN_GUI_END: bytes[2] = 'F'; break;
    case SOLIN_GUI_DELETE:
        bytes[1] = '[';
        bytes[2] = '3';
        bytes[3] = '~';
        return 4;
    default: return 0;
    }
    return 3;
}

int main(void)
{
    const char *args[] = {"/bin/sh"};
    int pair[2];

    pixels = user_alloc(WIDTH * HEIGHT * sizeof(*pixels));
    if (!pixels)
        return 1;
    long window = window_open(WIDTH, HEIGHT, "Terminal");
    if (window < 0)
        return 1;
    if (pty_open(pair, ROWS, COLS) < 0) {
        window_close(window);
        return 1;
    }
    const struct solin_spawn_options options = {
        .input_fd = pair[1], .output_fd = pair[1], .error_fd = pair[1],
        .flags = SOLIN_SPAWN_PTY_SESSION,
    };
    long shell = process_spawn(args[0], 1, args, &options);
    fd_close(pair[1]);
    if (shell < 0) {
        fd_close(pair[0]);
        window_close(window);
        return 1;
    }

    reset_screen();
    display(window);
    bool running = true;
    unsigned queued = 0;
    char input[256];
    while (running) {
        solin_gui_event_t event;
        long received = window_event_read(window, &event, false);
        while (received > 0) {
            if (event.type == SOLIN_WINDOW_CLOSE)
                goto done;
            if (event.type == SOLIN_WINDOW_FOCUS) {
                focused = event.value == SOLIN_GUI_PRESS;
                dirty = true;
            } else if (event.type == SOLIN_GUI_KEY && event.value != SOLIN_GUI_RELEASE &&
                       queued + 4 <= sizeof(input)) {
                queued += key_bytes(event.key, input + queued);
            }
            received = window_event_read(window, &event, false);
        }
        if (received < 0)
            break;

        if (queued) {
            long sent = fd_write(pair[0], input, queued);
            if (sent > 0) {
                queued -= sent;
                memmove(input, input + sent, queued);
            } else if (sent != SOLIN_FD_WOULD_BLOCK) {
                queued = 0;
            }
        }

        unsigned char output[2048];
        long count = pty_read(pair[0], output, sizeof(output), dirty ? 0 : 20);
        for (unsigned batch = 0; count > 0 && batch < 4; ++batch) {
            for (long i = 0; i < count; ++i)
                terminal_byte(output[i]);
            if (batch < 3)
                count = pty_read(pair[0], output, sizeof(output), 0);
        }
        if (dirty)
            display(window);
        running = count > 0 || count == SOLIN_FD_WOULD_BLOCK;
        if (!running && count == 0) {
            /* Keep the transcript visible until the user closes the window. */
            while (window_event_read(window, &event, true) > 0 && event.type != SOLIN_WINDOW_CLOSE) {}
        }
    }

done:
    fd_close(pair[0]);
    process_wait(shell, 0, 0);
    window_close(window);
    return 0;
}
