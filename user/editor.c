#include "window.h"
#include "desktop_apps.h"
#include "desktop_session.h"
#include "desktop_settings.h"
#include "native_font.h"
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

enum {
    WIDTH = SOLIN_DISPLAY_WIDTH, TOP = 90, HEIGHT = SOLIN_DISPLAY_HEIGHT - TOP,
    MIN_WIDTH = 570, MIN_HEIGHT = 316,
    BAND = 128, EVENT_BATCH = 16, TEXT_LIMIT = 48 * 1024,
    LIST_Y = TOP + DESKTOP_FILES_LIST_Y, LIST_ROWS = DESKTOP_FILES_LIST_ROWS,
    LIST_STEP = DESKTOP_FILES_LIST_STEP,
    TEXT_X = 250, TEXT_Y = 183,
    TRASH_ID_SIZE = 17, KEY_F2 = 60,
};

static unsigned length(const char *text);
static void copy(char *out, const char *in, unsigned bytes);
static const char *base_name(const char *path);

#include "editor_sftp.h"

enum color {
    BACKGROUND = 0xe9eeec, PAPER = 0xffffff,
    INK = 0x172b32, MUTED = 0x506267, EDGE = 0xb5c4c4,
    ACCENT = 0x17675d, TINT = 0xd4eae3,
    FIELD = 0xf6f8f6, DISABLED = 0xdde5e2, ERROR = 0x923b28,
};

enum focus {
    FILES, OPEN, OPEN_WITH, UP, PREVIOUS, NEXT, NEW, EDITOR, SAVE, REVERT, FILE_ACTIONS,
    MAIN_FOCUS_COUNT, NAME = MAIN_FOCUS_COUNT, CREATE, CANCEL,
    CHOOSE_EDITOR, CHOOSE_XEDIT, CHOOSE_MPV, CHOOSE_CANCEL,
    ACTION_SERVER, ACTION_RENAME, ACTION_FOLDER, ACTION_COPY, ACTION_CUT, ACTION_PASTE, ACTION_NEW_WINDOW,
    ACTION_MOVE_TO_TRASH, ACTION_TRASH, TRASH_CANCEL, TRASH_CONFIRM, FOCUS_COUNT,
};

enum name_operation { NAME_NONE, NAME_FILE, NAME_FOLDER, NAME_RENAME, NAME_SERVER };

struct rect {
    int x, y, w, h;
};

static const struct rect controls[FOCUS_COUNT] = {
    [FILES] = {DESKTOP_FILES_LIST_X, LIST_Y, DESKTOP_FILES_LIST_WIDTH, LIST_ROWS * LIST_STEP},
    [OPEN] = {24, 396, 80, 28}, [UP] = {162, 102, 48, 28},
    [OPEN_WITH] = {92, 102, 65, 28},
    [PREVIOUS] = {135, 396, 34, 28}, [NEXT] = {176, 396, 34, 28},
    [FILE_ACTIONS] = {107, 396, 25, 28},
    [NEW] = {487, 102, 52, 28}, [SAVE] = {550, 102, 58, 28},
    [EDITOR] = {243, 173, 370, 249}, [REVERT] = {393, 102, 83, 28},
    [NAME] = {126, 223, 388, 36}, [CREATE] = {417, 280, 97, 30},
    [CANCEL] = {312, 280, 94, 30},
    [CHOOSE_EDITOR] = {126, 234, 117, 30}, [CHOOSE_XEDIT] = {255, 234, 117, 30},
    [CHOOSE_MPV] = {321, 234, 83, 30}, [CHOOSE_CANCEL] = {397, 234, 117, 30},
    [TRASH_CANCEL] = {126, 234, 92, 30}, [TRASH_CONFIRM] = {358, 234, 156, 30},
};

static const char *const action_labels[] = {
    [ACTION_RENAME - ACTION_SERVER] = "Rename",
    [ACTION_FOLDER - ACTION_SERVER] = "New Folder",
    [ACTION_COPY - ACTION_SERVER] = "Copy",
    [ACTION_CUT - ACTION_SERVER] = "Cut",
    [ACTION_PASTE - ACTION_SERVER] = "Paste",
    [ACTION_NEW_WINDOW - ACTION_SERVER] = "New Window",
    [ACTION_MOVE_TO_TRASH - ACTION_SERVER] = "Move to Trash",
    [ACTION_TRASH - ACTION_SERVER] = "Trash",
};

struct editor {
    unsigned *pixels;
    struct rect clip;
    int width, height;
    enum desktop_text_size text_size;
    char directory[SFTP_PATH_MAX];
    struct files_row rows[LIST_ROWS];
    unsigned first_entry, row_count, selected;
    bool more;
    bool trash_view, trash_pending;
    char trash_ids[LIST_ROWS][TRASH_ID_SIZE];
    char trash_origins[LIST_ROWS][SOLIN_PATH_MAX];

    char document[SFTP_PATH_MAX];
    char *text, *saved, *scratch;
    unsigned *line_starts;
    unsigned size, saved_size, caret, anchor, line_count, first_line, first_column;
    bool dirty, selecting;
    unsigned paste_selection;
    bool paste_pending;

    enum focus focus;
    enum focus name_return_focus;
    enum name_operation naming;
    bool name_selected;
    bool xedit_available, mpv_available;
    char name[sizeof("sftp://") + SFTP_NAME_MAX + SFTP_PATH_MAX];
    char name_parent[SOLIN_PATH_MAX];
    char rename_source[SOLIN_PATH_MAX];
    unsigned name_size;
    const char *status;
    bool error;
    unsigned window;
    unsigned files_slot;
    struct solin_file_transfer transfer_drag, transfer_conflict;
    char transfer_destination[SOLIN_PATH_MAX];
    bool transfer_keep_both;

    struct {
        char authority[SFTP_NAME_MAX], pending_authority[SFTP_NAME_MAX];
        bool mpv_available;
        char local_directory[SOLIN_PATH_MAX], path[SFTP_PATH_MAX];
        struct sftp_request request;
        struct sftp_response response;
        long pid;
        int input, output;
        unsigned written, received;
        bool connected, connecting, cancelled;
    } remote;
};

static struct editor editor = {
    .width = WIDTH, .height = HEIGHT,
    .directory = "/", .focus = FILES, .line_count = 1,
    .status = "Enter to open   F2 Rename   Tab Move Focus",
};

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }

static const struct native_font *editor_font(const struct editor *d)
{
    return d->text_size == DESKTOP_TEXT_LARGE ? &native_font_editor_large : &native_font_editor_compact;
}

static const struct native_font *small_font(const struct editor *d)
{
    return d->text_size == DESKTOP_TEXT_LARGE ? &native_font_term_large : &native_font_term_compact;
}

static int text_step(const struct editor *d)
{
    return (int)editor_font(d)->height + (d->text_size == DESKTOP_TEXT_LARGE ? 4 : 2);
}

static unsigned list_rows(const struct editor *d)
{
    return min(LIST_ROWS, (d->height - DESKTOP_FILES_LIST_Y - DESKTOP_FILES_LIST_BOTTOM) / LIST_STEP);
}

static unsigned text_rows(const struct editor *d)
{
    struct rect text = controls[EDITOR];
    int bottom = text.y + text.h + d->height - HEIGHT;
    return 1 + (bottom - TEXT_Y - (int)editor_font(d)->height - 1) / text_step(d);
}

static unsigned text_columns(const struct editor *d)
{
    struct rect text = controls[EDITOR];
    int right = text.x + text.w + d->width - WIDTH;
    return (right - TEXT_X - 2) / editor_font(d)->advance;
}

static struct rect control_rect(const struct editor *d, enum focus control)
{
    int dx = d->width - WIDTH, dy = d->height - HEIGHT;
    if (control >= ACTION_SERVER && control <= ACTION_TRASH) {
        int height = max(24, (int)editor_font(d)->height + 4);
        int bottom = 394 + dy;
        int row = 1;
        if (!d->remote.connected) {
            height = min(height, (bottom - TOP - 4) / (ACTION_TRASH - ACTION_SERVER + 1));
            row = ACTION_TRASH - control + 1;
        }
        return (struct rect){24, bottom - row * height, 188, height};
    }
    struct rect r = controls[control];
    switch (control) {
    case FILES: r.h = list_rows(d) * LIST_STEP; break;
    case OPEN:
        if (d->trash_view)
            r.w = 88;
        r.y += dy; break;
    case OPEN_WITH:
        if (d->text_size == DESKTOP_TEXT_LARGE) {
            if (d->trash_view)
                r = (struct rect){102, 139, 110, 29};
            else {
                r.x = 94;
                r.w = 88;
            }
        } else if (d->trash_view) {
            r.x = 86;
            r.w = 71;
        }
        break;
    case UP:
        if (d->text_size == DESKTOP_TEXT_LARGE && !d->trash_view) {
            r.x = 184;
            r.w = 28;
        }
        break;
    case PREVIOUS: case NEXT: case FILE_ACTIONS: r.y += dy; break;
    case NEW: case SAVE: case REVERT:
        r.x += dx;
        if (control == REVERT && d->text_size == DESKTOP_TEXT_LARGE) {
            int left = 246 + 6 * (int)editor_font(d)->advance + 4;
            if (r.x < left) {
                r.w -= left - r.x;
                r.x = left;
            }
        }
        break;
    case EDITOR: r.w += dx; r.h += dy; break;
    case CHOOSE_EDITOR: case CHOOSE_XEDIT: case CHOOSE_MPV: case CHOOSE_CANCEL:
        if (d->mpv_available) {
            if (control == CHOOSE_EDITOR) r.w = 83;
            if (control == CHOOSE_XEDIT) r = (struct rect){223, 234, 83, 30};
            if (control == CHOOSE_CANCEL) r = (struct rect){419, 234, 95, 30};
        }
        r.x += dx / 2; r.y += dy / 2; break;
    case NAME: case CREATE: case CANCEL:
    case TRASH_CANCEL: case TRASH_CONFIRM:
        r.x += dx / 2; r.y += dy / 2; break;
    default: break;
    }
    return r;
}

static bool contains(struct rect r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static void fill(struct editor *d, struct rect r, unsigned color)
{
    int left = max(r.x, d->clip.x);
    int top = max(r.y, d->clip.y);
    int right = min(r.x + r.w, d->clip.x + d->clip.w);
    int bottom = min(r.y + r.h, d->clip.y + d->clip.h);
    for (int y = top; y < bottom; ++y)
        for (int x = left; x < right; ++x)
            d->pixels[(y - d->clip.y) * d->clip.w + x - d->clip.x] = color;
}

static void border(struct editor *d, struct rect r, int width, unsigned color)
{
    fill(d, (struct rect){r.x, r.y, r.w, width}, color);
    fill(d, (struct rect){r.x, r.y + r.h - width, r.w, width}, color);
    fill(d, (struct rect){r.x, r.y, width, r.h}, color);
    fill(d, (struct rect){r.x + r.w - width, r.y, width, r.h}, color);
}

static void glyph(struct editor *d, int x, int y, unsigned char c, const struct native_font *font,
                  unsigned color)
{
    int right = min(d->clip.x + d->clip.w - x, (int)font->advance);
    int bottom = min(d->clip.y + d->clip.h - y, (int)font->height);
    int left = max(0, d->clip.x - x);
    const unsigned char *mask = native_font_glyph(font, c);
    for (int row = max(0, d->clip.y - y); row < bottom; ++row) {
        unsigned *pixels = d->pixels + (y + row - d->clip.y) * d->clip.w;
        for (int col = left; col < right; ++col) {
            unsigned coverage = native_font_coverage(font, mask, row, col);
            if (coverage) {
                unsigned *pixel = pixels + (x + col - d->clip.x);
                *pixel = native_font_blend(color, *pixel, coverage);
            }
        }
    }
}

static unsigned length(const char *text)
{
    unsigned n = 0;
    while (text[n])
        ++n;
    return n;
}

static void copy(char *out, const char *in, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i)
        out[i] = in[i];
}

static int label_width(const struct native_font *font, const char *s)
{
    return (int)(length(s) * font->advance);
}

static void label(struct editor *d, int x, int y, const char *s, const struct native_font *font,
                  unsigned color, unsigned width)
{
    unsigned limit = width / font->advance;
    unsigned n = 0;
    while (s[n] && s[n] != '\n')
        ++n;
    for (unsigned i = 0; i < n && i < limit; ++i) {
        char c = n > limit && i + 3 >= limit ? '.' : s[i];
        glyph(d, x + (int)(i * font->advance), y, c, font, color);
    }
}

static void say(struct editor *d, const char *status, bool error)
{
    d->status = status;
    d->error = error;
}

static void file_error(struct editor *d, long error)
{
    say(d, file_error_text(error), true);
}

static bool transfer_selected(const struct editor *d);

static bool enabled(const struct editor *d, enum focus control)
{
    if (d->remote.connected &&
        (control == OPEN_WITH || control == NEW || (control >= ACTION_RENAME && control <= ACTION_TRASH)))
        return false;
    switch (control) {
    case FILES:
    case OPEN:
    case ACTION_RENAME:
    case ACTION_MOVE_TO_TRASH: return d->row_count != 0;
    case OPEN_WITH:
        if (d->trash_view)
            return d->trash_pending;
        return d->selected < d->row_count && d->rows[d->selected].kind == SOLIN_FILE_DATA;
    case ACTION_COPY:
    case ACTION_CUT: return transfer_selected(d);
    case CHOOSE_XEDIT: return d->xedit_available;
    case CHOOSE_MPV: return d->mpv_available;
    case UP: return d->trash_view || d->directory[1] != 0;
    case NEW:
    case FILE_ACTIONS: return !d->trash_view;
    case PREVIOUS: return d->first_entry != 0;
    case NEXT: return d->more;
    case EDITOR:
    case SAVE: return d->document[0] != 0;
    case REVERT: return d->dirty;
    default: return true;
    }
}

static void button(struct editor *d, enum focus control, const char *title, bool primary)
{
    struct rect r = control_rect(d, control);
    bool active = enabled(d, control);
    bool focus = d->focus == control;
    fill(d, r, !active ? DISABLED : primary ? ACCENT : PAPER);
    border(d, r, focus ? 2 : 1, focus || (primary && active) ? ACCENT : EDGE);
    const struct native_font *font = editor_font(d);
    if (control == OPEN_WITH || control == FILE_ACTIONS || label_width(font, title) > r.w - 6 ||
        ((control >= ACTION_SERVER && control <= ACTION_TRASH) && (int)font->height + 4 > r.h))
        font = small_font(d);
    if (label_width(font, title) > r.w - 4)
        font = &native_font_term_compact;
    int text_width = label_width(font, title);
    int top = (r.h - (int)font->height) / 2;
    if (focus && primary && active && top > 2) {
        int inset = min(3, top - 1);
        border(d, (struct rect){r.x + inset, r.y + inset, r.w - 2 * inset, r.h - 2 * inset}, 1, PAPER);
    }
    label(d, r.x + (r.w - text_width) / 2 + 1, r.y + top, title, font,
          active && primary ? PAPER : active ? INK : MUTED, r.w - 4);
}

static void folder_icon(struct editor *d, int x, int y)
{
    fill(d, (struct rect){x, y + 2, 8, 3}, ACCENT);
    fill(d, (struct rect){x, y + 5, 16, 10}, ACCENT);
    fill(d, (struct rect){x + 2, y + 7, 12, 6}, TINT);
}

static void file_icon(struct editor *d, int x, int y, unsigned kind)
{
    if (kind == SOLIN_FILE_DIRECTORY) {
        folder_icon(d, x, y);
        return;
    }
    border(d, (struct rect){x + 2, y + 1, 12, 15}, 1, MUTED);
    fill(d, (struct rect){x + 5, y + 6, 6, 1}, MUTED);
    fill(d, (struct rect){x + 5, y + 10, 6, 1}, MUTED);
}

static bool remote_movie_selected(const struct editor *d);

static void draw_files(struct editor *d)
{
    const struct native_font *font = editor_font(d);
    const struct rect panel = {DESKTOP_FILES_PANEL_X, TOP,
        DESKTOP_FILES_PANEL_RIGHT - DESKTOP_FILES_PANEL_X, d->height - DESKTOP_FILES_PANEL_BOTTOM};
    fill(d, panel, PAPER);
    border(d, panel, 1, EDGE);
    label(d, d->text_size == DESKTOP_TEXT_LARGE ? 20 : 27, 109, d->remote.connected ? "SFTP" : "Files", font, INK, 70);
    button(d, UP, d->trash_view ? "Back" : "Up", false);
    fill(d, (struct rect){24, 138, 188, 31}, FIELD);
    label(d, 30, 138 + (31 - (int)font->height) / 2 + 3, d->trash_view ? "Trash" : d->directory,
          font, MUTED, 168);
    if (d->remote.connected)
        label(d, 88, 110, d->remote.authority, small_font(d), MUTED, 70);
    else
        button(d, OPEN_WITH, d->trash_view ? "Empty Trash" : "Open With", false);
    for (unsigned i = 0; i < d->row_count; ++i) {
        int y = LIST_Y + (int)i * LIST_STEP;
        if (i == d->selected) {
            struct rect row = {24, y, 188, LIST_STEP};
            fill(d, row, TINT);
            if (d->focus == FILES)
                border(d, row, 2, ACCENT);
        }
        file_icon(d, 32, y + 5, d->rows[i].kind);
        int inset = d->text_size == DESKTOP_TEXT_LARGE ? 1 : 6;
        unsigned width = d->text_size == DESKTOP_TEXT_LARGE ? 154 : 144;
        label(d, 55, y + inset, d->rows[i].name, font, INK, width);
    }
    if (!d->row_count)
        label(d, 30, 187, "No entries", font, MUTED, 156);
    const char *action = d->trash_view ? "Restore" :
                         remote_movie_selected(d) ? "Play" : "Open";
    button(d, OPEN, action, false);
    if (!d->trash_view)
        button(d, FILE_ACTIONS, "...", false);
    button(d, PREVIOUS, "<", false);
    button(d, NEXT, ">", false);
}

static unsigned next_character(const struct editor *d, unsigned at)
{
    if (at >= d->size)
        return d->size;
    unsigned char c = d->text[at++];
    if (c >= 0xc2 && c <= 0xf4) {
        unsigned extra = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        while (extra-- && at < d->size && ((unsigned char)d->text[at] & 0xc0) == 0x80)
            ++at;
    } else if (c == '\r' && at < d->size && d->text[at] == '\n') {
        ++at;
    }
    return at;
}

static unsigned previous_character(const struct editor *d, unsigned at)
{
    if (!at)
        return 0;
    unsigned start = at - 1;
    if (d->text[start] == '\n' && start && d->text[start - 1] == '\r')
        return start - 1;
    while (start && at - start < 4 && ((unsigned char)d->text[start] & 0xc0) == 0x80)
        --start;
    return next_character(d, start) == at ? start : at - 1;
}

static void index_lines(struct editor *d)
{
    d->line_count = 1;
    for (unsigned i = 0; i < d->size;) {
        char c = d->text[i];
        i = next_character(d, i);
        if (c == '\n' || c == '\r')
            d->line_starts[d->line_count++] = i;
    }
}

static unsigned line_at(const struct editor *d, unsigned at)
{
    unsigned lo = 0, hi = d->line_count;
    while (lo + 1 < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (d->line_starts[mid] <= at)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

static unsigned line_end(const struct editor *d, unsigned line)
{
    if (line + 1 == d->line_count)
        return d->size;
    return previous_character(d, d->line_starts[line + 1]);
}

static unsigned column_at(const struct editor *d, unsigned line, unsigned at)
{
    unsigned column = 0;
    for (unsigned i = d->line_starts[line]; i < at; i = next_character(d, i))
        ++column;
    return column;
}

static unsigned character_at(const struct editor *d, unsigned line, unsigned column)
{
    unsigned at = d->line_starts[line], end = line_end(d, line);
    while (column-- && at < end)
        at = next_character(d, at);
    return at;
}

static unsigned selection_start(const struct editor *d)
{
    return min(d->caret, d->anchor);
}

static unsigned selection_end(const struct editor *d)
{
    return max(d->caret, d->anchor);
}

static void follow_caret(struct editor *d)
{
    unsigned line = line_at(d, d->caret);
    unsigned column = column_at(d, line, d->caret);
    if (line < d->first_line)
        d->first_line = line;
    else if (line >= d->first_line + text_rows(d))
        d->first_line = line - text_rows(d) + 1;
    if (column < d->first_column)
        d->first_column = column;
    else if (column > d->first_column + text_columns(d))
        d->first_column = column - text_columns(d);
}

static const char *base_name(const char *path)
{
    const char *name = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/')
            name = p + 1;
    return name;
}

static void draw_document(struct editor *d)
{
    const struct native_font *font = editor_font(d);
    int step = text_step(d), cell = font->advance;
    unsigned columns = text_columns(d);
    if (!d->document[0]) {
        label(d, TEXT_X, 190, "Open a file or click New", font, MUTED, columns * cell);
        return;
    }

    unsigned caret_line = line_at(d, d->caret);
    unsigned start = selection_start(d), finish = selection_end(d);
    for (unsigned i = 0; i < text_rows(d) && d->first_line + i < d->line_count; ++i) {
        int y = TEXT_Y + (int)i * step;
        int row_top = y - 2, row_height = font->height + 2;
        if (row_top + row_height <= d->clip.y || row_top >= d->clip.y + d->clip.h)
            continue;
        unsigned line = d->first_line + i;
        unsigned at = character_at(d, line, d->first_column);
        unsigned end = line_end(d, line);
        if (d->focus == EDITOR && caret_line == line)
            fill(d, (struct rect){245, row_top, d->width - 274, row_height}, FIELD);
        unsigned j = 0;
        for (; at < end && j < columns; ++j) {
            unsigned char c = d->text[at];
            if (at >= start && at < finish)
                fill(d, (struct rect){TEXT_X + (int)j * cell, row_top, cell, row_height}, TINT);
            glyph(d, TEXT_X + (int)j * cell, y, c == '\t' ? ' ' : c, font, INK);
            at = next_character(d, at);
        }
        if (at == end && j < columns && line + 1 < d->line_count &&
            at >= start && at < finish && column_at(d, line, end) >= d->first_column)
            fill(d, (struct rect){TEXT_X + (int)j * cell, row_top, cell, row_height}, TINT);
        if (d->focus == EDITOR && caret_line == line) {
            unsigned col = column_at(d, line, d->caret) - d->first_column;
            fill(d, (struct rect){TEXT_X + (int)col * cell - 1, y - 1, 1, (int)font->height}, ACCENT);
        }
    }
}

static void draw_editor(struct editor *d)
{
    const struct native_font *font = editor_font(d);
    struct rect panel = {232, TOP, d->width - 248, d->height - 47};
    fill(d, panel, PAPER);
    border(d, panel, 1, EDGE);
    label(d, 246, 109, "Editor", font, INK, 96);
    button(d, REVERT, "Revert", false);
    button(d, NEW, "New", false);
    button(d, SAVE, "Save", true);
    fill(d, (struct rect){243, 138, d->width - 270, 31}, FIELD);
    int heading_y = 138 + (31 - (int)font->height) / 2 + 3;
    label(d, TEXT_X, heading_y, d->document[0] ? base_name(d->document) : "No file open",
          font, MUTED, d->width - TEXT_X - 53);
    if (d->dirty)
        label(d, d->width - 47, heading_y, "*", font, ERROR, font->advance);
    border(d, control_rect(d, EDITOR), d->focus == EDITOR ? 2 : 1,
           d->focus == EDITOR ? ACCENT : EDGE);
    draw_document(d);
}

static void draw_dialog(struct editor *d)
{
    const struct native_font *font = editor_font(d);
    struct rect field = control_rect(d, NAME);
    struct rect dialog = {field.x - 17, field.y - 61, 422, 164};
    fill(d, (struct rect){dialog.x + 6, dialog.y + 7, dialog.w, dialog.h}, EDGE);
    fill(d, dialog, PAPER);
    border(d, dialog, 2, ACCENT);
    const char *title = d->naming == NAME_SERVER ? "Connect to Server" :
                        d->naming == NAME_RENAME ? "Rename" :
                        d->naming == NAME_FOLDER ? "New Folder" : "New text file";
    int title_y = dialog.y + (d->text_size == DESKTOP_TEXT_LARGE ? 7 : 17);
    label(d, field.x, title_y, title, font, INK, field.w);
    label(d, field.x, title_y + (int)font->height + 5,
          d->naming == NAME_SERVER ? "sftp://user@host[:port][/path]" : d->name_parent, font, MUTED, field.w);
    fill(d, field, FIELD);
    border(d, field, d->focus == NAME ? 2 : 1, d->focus == NAME ? ACCENT : EDGE);
    unsigned columns = (field.w - 24) / font->advance;
    unsigned first = d->name_size > columns ? d->name_size - columns : 0;
    int y = field.y + (field.h - (int)font->height) / 2 + 2;
    int name_width = (int)((d->name_size - first) * font->advance);
    if (d->name_selected)
        fill(d, (struct rect){field.x + 10, y - 2, name_width, (int)font->height + 2}, TINT);
    label(d, field.x + 10, y, d->name + first, font, INK, columns * font->advance);
    if (d->focus == NAME && !d->name_selected)
        fill(d, (struct rect){field.x + 9 + name_width, y - 1, 1, (int)font->height}, ACCENT);
    button(d, CANCEL, "Cancel", false);
    button(d, CREATE, d->naming == NAME_SERVER ? "Connect" :
           d->naming == NAME_RENAME ? "Rename" : "Create", true);
}

static bool choosing_app(const struct editor *d)
{
    return d->focus >= CHOOSE_EDITOR && d->focus <= CHOOSE_CANCEL;
}

static bool actions_menu(const struct editor *d)
{
    return d->focus >= ACTION_SERVER && d->focus <= ACTION_TRASH;
}

static bool trash_confirming(const struct editor *d)
{
    return d->focus == TRASH_CANCEL || d->focus == TRASH_CONFIRM;
}

static void draw_trash_confirmation(struct editor *d);

static void draw_actions(struct editor *d)
{
    struct rect first = control_rect(d, ACTION_SERVER);
    int rows = d->remote.connected ? 1 : ACTION_TRASH - ACTION_SERVER + 1;
    struct rect menu = {first.x - 3, first.y - 3, first.w + 6, rows * first.h + 6};
    fill(d, (struct rect){menu.x + 4, menu.y + 4, menu.w, menu.h}, EDGE);
    fill(d, menu, PAPER);
    border(d, menu, 2, ACCENT);
    button(d, ACTION_SERVER, d->remote.connected ? "Disconnect" : "Connect to Server",
           d->focus == ACTION_SERVER);
    if (!d->remote.connected)
        for (enum focus i = ACTION_RENAME; i <= ACTION_TRASH; ++i)
            button(d, i, action_labels[i - ACTION_SERVER], d->focus == i);
}

static void draw_open_with(struct editor *d)
{
    const struct native_font *font = editor_font(d);
    struct rect first = control_rect(d, CHOOSE_EDITOR);
    struct rect dialog = {first.x - 17, first.y - 72, 422, 122};
    fill(d, (struct rect){dialog.x + 6, dialog.y + 7, dialog.w, dialog.h}, EDGE);
    fill(d, dialog, PAPER);
    border(d, dialog, 2, ACCENT);
    label(d, first.x, dialog.y + 17, "Open With", font, INK, 388);
    label(d, first.x, dialog.y + 40 + (d->text_size == DESKTOP_TEXT_LARGE ? 4 : 0),
          d->rows[d->selected].name, font, MUTED, 388);
    button(d, CHOOSE_EDITOR, "Editor", false);
    button(d, CHOOSE_XEDIT, "xedit", false);
    if (d->mpv_available)
        button(d, CHOOSE_MPV, "mpv", false);
    button(d, CHOOSE_CANCEL, "Cancel", false);
}

static void draw_transfer_conflict(struct editor *d);

static void draw(struct editor *d)
{
    fill(d, (struct rect){0, TOP, d->width, d->height}, BACKGROUND);
    draw_files(d);
    draw_editor(d);
    fill(d, (struct rect){0, TOP + d->height - 35, d->width, 1}, EDGE);
    const struct native_font *font = editor_font(d);
    int status_y = TOP + d->height - (d->text_size == DESKTOP_TEXT_LARGE ? 29 : 23);
    label(d, 17, status_y, d->status, font, d->error ? ERROR : MUTED, d->width - 34);
    if (d->transfer_conflict.path[0])
        draw_transfer_conflict(d);
    else if (d->naming)
        draw_dialog(d);
    else if (choosing_app(d) && enabled(d, OPEN_WITH))
        draw_open_with(d);
    else if (actions_menu(d))
        draw_actions(d);
    else if (trash_confirming(d))
        draw_trash_confirmation(d);
}

static bool repaint(struct editor *d)
{
    for (int y = TOP; y < TOP + d->height; y += BAND) {
        d->clip = (struct rect){0, y, d->width, min(BAND, TOP + d->height - y)};
        draw(d);
        long result = window_present(d->window, 0, y - TOP, d->width, d->clip.h, d->pixels,
                                     d->width, y + d->clip.h == TOP + d->height);
        /* A pending resize may have made this band's geometry stale. */
        if (result < 0)
            return result == SOLIN_DISPLAY_INVALID;
    }
    return true;
}

static bool join_path_in(const char *directory, const char *name, char *path, unsigned capacity)
{
    unsigned prefix = length(directory), suffix = length(name);
    unsigned separator = prefix > 1;
    if (prefix + separator + suffix >= capacity)
        return false;
    copy(path, directory, prefix);
    if (separator)
        path[prefix++] = '/';
    copy(path + prefix, name, suffix + 1);
    return true;
}

static bool join_path(const char *directory, const char *name, char path[SOLIN_PATH_MAX])
{
    return join_path_in(directory, name, path, SOLIN_PATH_MAX);
}

static bool trash_internal(const char *directory, const char *entry);
static void trash_refresh(struct editor *d);

static void parent_path(const char *path, char *parent)
{
    unsigned prefix = base_name(path) - path;
    unsigned keep = prefix > 1 ? prefix - 1 : 1;
    copy(parent, path, keep);
    parent[keep] = 0;
}

static bool remote_start(struct editor *d, unsigned operation, const char *path, unsigned first);
static void remote_connect(struct editor *d);

static void refresh(struct editor *d)
{
    if (d->remote.connected)
        return;
    if (d->trash_view) {
        trash_refresh(d);
        return;
    }
    struct solin_file_info_long info;
    d->row_count = 0;
    d->more = false;
    /* Only the root listing filters an internal entry. */
    unsigned first = strcmp(d->directory, "/") ? d->first_entry : 0;
    unsigned seen = first;
    long result;
    for (unsigned index = first; (result = file_stat_long(d->directory, &info, index)) > 0; ++index) {
        if (trash_internal(d->directory, info.name) || seen++ < d->first_entry)
            continue;
        if (d->row_count == list_rows(d)) {
            d->more = true;
            break;
        }
        struct files_row *row = &d->rows[d->row_count++];
        row->kind = info.kind;
        copy(row->name, info.name, sizeof(info.name));
    }
    if (d->selected >= d->row_count)
        d->selected = d->row_count ? d->row_count - 1 : 0;
    if (result < 0)
        file_error(d, result);
}

static void reveal_entry(struct editor *d, const char *name)
{
    struct solin_file_info_long info;
    unsigned seen = 0;
    for (unsigned index = 0; file_stat_long(d->directory, &info, index) > 0; ++index) {
        if (trash_internal(d->directory, info.name))
            continue;
        if (!strcmp(info.name, name)) {
            unsigned rows = list_rows(d);
            d->selected = seen % rows;
            d->first_entry = seen - d->selected;
            break;
        }
        ++seen;
    }
    refresh(d);
}

struct files_window_state {
    char directory[SOLIN_PATH_MAX], document[SOLIN_PATH_MAX];
};

static void files_state_path(const struct editor *d, char path[sizeof(DESKTOP_FILES_STATE_PATH)])
{
    copy(path, DESKTOP_FILES_STATE_PATH, sizeof(DESKTOP_FILES_STATE_PATH));
    path[sizeof(DESKTOP_FILES_STATE_PATH) - 2] += d->files_slot;
}

static void remember_location(const struct editor *d)
{
    if (d->remote.connected)
        return;
    char path[sizeof(DESKTOP_FILES_STATE_PATH)];
    struct files_window_state state = {0};
    files_state_path(d, path);
    copy(state.directory, d->directory, length(d->directory) + 1);
    if (d->files_slot)
        copy(state.document, d->document, length(d->document) + 1);
    file_write(path, &state, sizeof(state), 0);
}

static void navigate(struct editor *d, const char *directory)
{
    copy(d->directory, directory, length(directory) + 1);
    d->first_entry = d->selected = 0;
    d->focus = FILES;
    say(d, "Enter to open   F2 Rename   Tab Move Focus", false);
    refresh(d);
    remember_location(d);
}

static void go_up(struct editor *d)
{
    char parent[SFTP_PATH_MAX];
    parent_path(d->directory, parent);
    if (d->remote.connected)
        remote_start(d, SFTP_LIST, parent, 0);
    else
        navigate(d, parent);
}

static void choose_page(struct editor *d, bool next)
{
    unsigned rows = list_rows(d);
    if (d->remote.connected) {
        remote_start(d, SFTP_LIST, d->directory,
                     next ? d->first_entry + rows : d->first_entry >= rows ? d->first_entry - rows : 0);
        return;
    }
    if (next)
        d->first_entry += rows;
    else
        d->first_entry -= rows;
    d->selected = next ? 0 : rows - 1;
    d->focus = FILES;
    refresh(d);
}

static void resize(struct editor *d, unsigned width, unsigned height)
{
    unsigned old_rows = list_rows(d);
    d->width = width;
    d->height = height;
    unsigned rows = list_rows(d);
    if (d->remote.connected && rows != old_rows) {
        if (d->row_count > rows)
            d->row_count = rows;
        if (d->row_count <= d->selected)
            d->selected = d->row_count ? d->row_count - 1 : 0;
        if (!d->remote.pid)
            remote_start(d, SFTP_LIST, d->directory, d->first_entry);
    } else if (rows != old_rows) {
        unsigned entry = d->first_entry + d->selected;
        d->selected = entry % rows;
        d->first_entry = entry - d->selected;
        refresh(d);
    }
    if (choosing_app(d) && !enabled(d, OPEN_WITH))
        d->focus = FILES;
    follow_caret(d);
}

static void set_document(struct editor *d, const char *path, unsigned size)
{
    copy(d->document, path, length(path) + 1);
    copy(d->text, d->scratch, size);
    copy(d->saved, d->scratch, size);
    d->size = d->saved_size = size;
    d->caret = d->anchor = d->first_line = d->first_column = 0;
    d->paste_pending = d->selecting = false;
    d->dirty = false;
    d->focus = EDITOR;
    index_lines(d);
}

static bool can_leave(struct editor *d)
{
    if (!d->dirty)
        return true;
    say(d, "Save or revert changes first.", true);
    return false;
}

static bool open_text(struct editor *d, const char *path, unsigned size)
{
    for (unsigned i = 0; i < size; ++i) {
        unsigned char c = d->scratch[i];
        if (c < ' ' && c != '\t' && c != '\n' && c != '\r') {
            say(d, "This file contains binary data.", true);
            return false;
        }
    }
    set_document(d, path, size);
    say(d, d->remote.connected ? "Opened remote file." : "Opened file.", false);
    return true;
}

static bool load_document(struct editor *d, const char *path)
{
    long size = file_read(path, d->scratch, TEXT_LIMIT);
    if (size == SOLIN_FILE_BUFFER_SMALL)
        say(d, "This editor supports files up to 48 KiB.", true);
    else if (size < 0)
        file_error(d, size);
    else
        return open_text(d, path, (unsigned)size);
    return false;
}

static void remember_document(const struct editor *d)
{
    if (d->remote.connected)
        return;
    if (!d->files_slot)
        file_write(DESKTOP_DOCUMENT_PATH, d->document, length(d->document), 0);
    remember_location(d);
}

static bool restore_document(struct editor *d, const char *path)
{
    struct solin_file_info_long info;
    return file_stat_long(path, &info, SOLIN_FILE_SELF) == 1 && info.kind == SOLIN_FILE_DATA &&
           load_document(d, path);
}

static void restore_legacy_document(struct editor *d)
{
    char path[SOLIN_PATH_MAX];
    long size = file_read(DESKTOP_DOCUMENT_PATH, path, sizeof(path) - 1);
    if (size <= 1 || path[0] != '/')
        return;
    for (long i = 0; i < size; ++i)
        if (!path[i])
            return;
    path[size] = 0;
    if (restore_document(d, path)) {
        unsigned prefix = base_name(path) - path;
        unsigned parent = prefix > 1 ? prefix - 1 : 1;
        copy(d->directory, path, parent);
        d->directory[parent] = 0;
    }
}

static void restore_location(struct editor *d)
{
    char path[sizeof(DESKTOP_FILES_STATE_PATH)];
    struct files_window_state state;
    files_state_path(d, path);
    if (!d->files_slot)
        restore_legacy_document(d);
    if (file_read(path, &state, sizeof(state)) != sizeof(state))
        return;
    if (d->files_slot && state.document[0] == '/' && !state.document[sizeof(state.document) - 1])
        restore_document(d, state.document);
    struct solin_file_info_long info;
    if (state.directory[0] == '/' && !state.directory[sizeof(state.directory) - 1] &&
        file_stat_long(state.directory, &info, SOLIN_FILE_SELF) == 1 && info.kind == SOLIN_FILE_DIRECTORY)
        copy(d->directory, state.directory, length(state.directory) + 1);
}

static bool extension_is(const char *path, const char *extension)
{
    size_t length = strlen(path), suffix = strlen(extension);
    return length >= suffix && !strcmp(path + length - suffix, extension);
}

static bool movie_file(const char *path)
{
    return extension_is(path, ".mpg") || extension_is(path, ".mpeg") || extension_is(path, ".mp4");
}

static bool remote_movie_selected(const struct editor *d)
{
    if (!d->remote.connected || !d->remote.mpv_available ||
        d->selected >= d->row_count || d->rows[d->selected].kind != SOLIN_FILE_DATA)
        return false;
    const char *path = d->rows[d->selected].name;
    unsigned split = length(path);
    while (split && path[split] != '.')
        --split;
    if (!split)
        return false;
    char extension[8];
    unsigned size = length(path + split);
    if (size >= sizeof(extension))
        return false;
    for (unsigned i = 0; i <= size; ++i) {
        char ch = path[split + i];
        extension[i] = ch >= 'A' && ch <= 'Z' ? ch + 'a' - 'A' : ch;
    }
    const char *const supported[] = {".mp4", ".m4v", ".mkv", ".mov", ".webm", ".avi",
                                      ".mpg", ".mpeg", ".ts", ".m2ts"};
    for (unsigned i = 0; i < sizeof(supported) / sizeof(*supported); ++i)
        if (!strcmp(extension, supported[i]))
            return true;
    return false;
}

static void launch_movie(struct editor *d, const char *path)
{
    bool film = extension_is(path, ".mp4");
    const char *args[] = {"/bin/movie", film ? "--film" : path, path};
    const struct solin_spawn_options options = {-1, 1, 2, 0, 0};
    if (process_spawn(args[0], film ? 3 : 2, args, &options) > 0)
        say(d, "Opened in Movie Player.", false);
    else
        say(d, "Could not open Movie Player.", true);
}

static void open_selected(struct editor *d, bool associated)
{
    if (d->selected >= d->row_count)
        return;
    char path[SFTP_PATH_MAX];
    unsigned capacity = d->remote.connected ? sizeof(path) : SOLIN_PATH_MAX;
    if (!join_path_in(d->directory, d->rows[d->selected].name, path, capacity)) {
        file_error(d, SOLIN_FILE_NAME_TOO_LONG);
        return;
    }
    if (d->remote.connected) {
        if (d->rows[d->selected].kind == SOLIN_FILE_DIRECTORY)
            remote_start(d, SFTP_LIST, path, 0);
        else if (associated && remote_movie_selected(d))
            remote_start(d, SFTP_PLAY, path, 0);
        else if (can_leave(d))
            remote_start(d, SFTP_LOAD, path, 0);
        return;
    }
    struct solin_file_info_long info;
    long result = file_stat_long(path, &info, SOLIN_FILE_SELF);
    if (result < 0) {
        refresh(d);
        file_error(d, result);
    } else if (info.kind == SOLIN_FILE_DIRECTORY) {
        navigate(d, path);
    } else if (info.kind != SOLIN_FILE_DATA) {
        say(d, "Choose a text file.", true);
    } else if (associated && movie_file(path)) {
        launch_movie(d, path);
    } else if (can_leave(d))
        load_document(d, path);
}

static void choose_app(struct editor *d)
{
    struct desktop_app app;
    d->xedit_available = desktop_app_read("xedit.app", &app);
    d->mpv_available = desktop_app_read("mpv.app", &app);
    d->focus = CHOOSE_EDITOR;
}

static void launch_registered_app(struct editor *d, const char *entry,
                                  const char *success, const char *failure)
{
    char path[SOLIN_PATH_MAX];
    struct solin_file_info_long info;
    struct desktop_app app;
    d->focus = OPEN_WITH;
    if (!enabled(d, OPEN_WITH))
        return;
    if (!join_path(d->directory, d->rows[d->selected].name, path)) {
        file_error(d, SOLIN_FILE_NAME_TOO_LONG);
        return;
    }
    long result = file_stat_long(path, &info, SOLIN_FILE_SELF);
    if (result < 0) {
        refresh(d);
        file_error(d, result);
    } else if (info.kind != SOLIN_FILE_DATA) {
        refresh(d);
        say(d, "Choose a regular file.", true);
    } else if (!desktop_app_read(entry, &app) || desktop_app_spawn(&app, path) <= 0) {
        say(d, failure, true);
    } else {
        say(d, success, false);
    }
}

static long publish(const char *path, const char *text, unsigned size,
                    const char *expected, unsigned expected_size)
{
    /* SSH enrollment protects /root from other accounts. Standalone disks may lack it. */
    char directory[] = "/root/.desktop-0000000000000000";
    char stage[sizeof(directory) + sizeof("/text") - 1];
    const char *staging_directory = directory;
    struct solin_file_info_long info;
    if (file_stat_long("/root", &info, SOLIN_FILE_SELF) != 1 || info.kind != SOLIN_FILE_DIRECTORY) {
        long enrollment = file_stat_long("/etc/dropbear/dev-enabled", &info, SOLIN_FILE_SELF);
        if (enrollment != SOLIN_FILE_MISSING && enrollment != SOLIN_FILE_PARENT_MISSING)
            return SOLIN_FILE_INVALID;
        staging_directory += sizeof("/root") - 1;
    }
    const char hex[] = "0123456789abcdef";
    static unsigned serial;
    long result = SOLIN_FILE_EXISTS;
    for (unsigned retries = 0; retries < 4 && result == SOLIN_FILE_EXISTS; ++retries) {
        unsigned long id = system_uptime_ms() << 16 | (++serial & 0xffffu);
        for (unsigned i = 0; i < 16; ++i)
            directory[sizeof(directory) - 2 - i] = hex[(id >> (4 * i)) & 15u];
        result = file_mkdir(staging_directory);
    }
    if (result < 0)
        return result;
    unsigned directory_size = length(staging_directory);
    copy(stage, staging_directory, directory_size);
    copy(stage + directory_size, "/text", sizeof("/text"));
    result = file_write(stage, text, size, 0);
    if (result >= 0)
        result = file_rename_if(stage, path, expected, expected_size);
    if (result < 0)
        file_remove(stage);
    file_remove(staging_directory);
    return result;
}

static void save(struct editor *d)
{
    if (!d->document[0])
        return;
    if (!d->dirty) {
        remember_document(d);
        say(d, "No unsaved changes.", false);
        return;
    }
    if (d->remote.connected) {
        remote_start(d, SFTP_SAVE, d->document, 0);
        return;
    }
    long result = publish(d->document, d->text, d->size, d->saved, d->saved_size);
    if (result == SOLIN_FILE_CHANGED)
        say(d, "The file changed on disk. Edits are still open.", true);
    else if (result < 0)
        file_error(d, result);
    else {
        copy(d->saved, d->text, d->size);
        d->saved_size = d->size;
        d->dirty = false;
        remember_document(d);
        say(d, "Saved file.", false);
        refresh(d);
    }
}

static void revert(struct editor *d)
{
    copy(d->text, d->saved, d->saved_size);
    d->size = d->saved_size;
    d->caret = d->anchor = 0;
    d->paste_pending = d->selecting = false;
    d->dirty = false;
    d->focus = EDITOR;
    index_lines(d);
    follow_caret(d);
    say(d, "Restored saved text.", false);
}

static bool rename_entry(struct editor *d, const char *path)
{
    unsigned source_size = length(d->rename_source);
    bool affects_document = length(d->document) >= source_size &&
                            !memcmp(d->document, d->rename_source, source_size) &&
                            (!d->document[source_size] || d->document[source_size] == '/');
    char document[SOLIN_PATH_MAX];
    if (affects_document) {
        unsigned path_size = length(path);
        const char *suffix = d->document + source_size;
        unsigned suffix_size = length(suffix);
        if (path_size + suffix_size >= sizeof(document)) {
            file_error(d, SOLIN_FILE_NAME_TOO_LONG);
            return false;
        }
        copy(document, path, path_size);
        copy(document + path_size, suffix, suffix_size + 1);
    }
    bool changed = strcmp(d->rename_source, path) != 0;
    long result = changed ? file_rename_if(d->rename_source, path, NULL, 0) : 0;
    if (result < 0) {
        file_error(d, result == SOLIN_FILE_CHANGED ? SOLIN_FILE_EXISTS : result);
        return false;
    }
    say(d, changed ? "Renamed entry." : "Name unchanged.", false);
    if (affects_document) {
        copy(d->document, document, length(document) + 1);
        if (changed)
            remember_document(d);
        d->focus = EDITOR;
    } else {
        d->focus = FILES;
    }
    return true;
}

static void submit_name(struct editor *d)
{
    d->focus = NAME;
    if (d->naming == NAME_SERVER) {
        remote_connect(d);
        return;
    }
    if (!d->name_size || (d->name[0] == '.' &&
        (d->name_size == 1 || (d->name_size == 2 && d->name[1] == '.')))) {
        say(d, "Enter a name other than . or ..", true);
        return;
    }
    if (trash_internal(d->name_parent, d->name)) {
        say(d, "That name is reserved for Trash.", true);
        return;
    }
    char path[SOLIN_PATH_MAX];
    if (!join_path(d->name_parent, d->name, path)) {
        file_error(d, SOLIN_FILE_NAME_TOO_LONG);
        return;
    }
    if (d->naming == NAME_RENAME) {
        if (!rename_entry(d, path))
            return;
    } else {
        long result = d->naming == NAME_FOLDER ? file_mkdir(path) : publish(path, "", 0, NULL, 0);
        if (result < 0) {
            file_error(d, result == SOLIN_FILE_CHANGED ? SOLIN_FILE_EXISTS : result);
            return;
        }
        if (d->naming == NAME_FOLDER) {
            d->focus = FILES;
            say(d, "Created folder.", false);
        } else {
            set_document(d, path, 0);
            remember_document(d);
            say(d, "Created file.", false);
        }
    }
    enum name_operation operation = d->naming;
    d->naming = NAME_NONE;
    if (operation != NAME_FILE && !d->trash_view && !strcmp(d->directory, d->name_parent))
        reveal_entry(d, d->name);
    else
        refresh(d);
    if (operation != NAME_FILE)
        window_call(SOLIN_WINDOW_FILES, d->window, SOLIN_FILES_CHANGED, 0);
}

static const char *name_prompt(const struct editor *d)
{
    if (d->naming == NAME_SERVER)
        return "Use a server already pinned for dev.";
    if (d->naming == NAME_RENAME)
        return "Enter the new name.";
    if (d->naming == NAME_FOLDER)
        return "Enter a name for the new folder.";
    return "Enter a name for the new file.";
}

static void begin_name(struct editor *d, enum name_operation operation, enum focus return_focus)
{
    if ((operation == NAME_FILE || operation == NAME_SERVER) && !can_leave(d))
        return;
    d->name_size = 0;
    d->name[0] = 0;
    d->name_selected = false;
    copy(d->name_parent, d->directory, length(d->directory) + 1);
    if (operation == NAME_RENAME) {
        if (return_focus == EDITOR) {
            copy(d->rename_source, d->document, length(d->document) + 1);
            parent_path(d->rename_source, d->name_parent);
        } else if (!join_path(d->directory, d->rows[d->selected].name, d->rename_source)) {
            d->focus = return_focus;
            file_error(d, SOLIN_FILE_NAME_TOO_LONG);
            return;
        }
        const char *name = base_name(d->rename_source);
        d->name_size = length(name);
        copy(d->name, name, d->name_size + 1);
        d->name_selected = true;
    }
    d->naming = operation;
    d->name_return_focus = return_focus;
    d->focus = NAME;
    say(d, name_prompt(d), false);
}

static void cancel_name(struct editor *d)
{
    d->focus = d->name_return_focus;
    d->naming = NAME_NONE;
    say(d, "Canceled.", false);
}

static void step_action(struct editor *d, bool forward)
{
    do {
        if (forward)
            d->focus = d->focus == ACTION_TRASH ? ACTION_SERVER : d->focus + 1;
        else
            d->focus = d->focus == ACTION_SERVER ? ACTION_TRASH : d->focus - 1;
    } while (!enabled(d, d->focus));
}

#include "editor_transfer.h"
#include "editor_trash.h"
#include "editor_remote.h"

static void activate(struct editor *d)
{
    switch (d->focus) {
    case FILES:
    case OPEN:
        if (d->trash_view)
            trash_restore(d);
        else
            open_selected(d, true);
        break;
    case OPEN_WITH:
        if (d->trash_view)
            d->focus = TRASH_CANCEL;
        else
            choose_app(d);
        break;
    case UP:
        if (d->trash_view)
            trash_close(d);
        else
            go_up(d);
        break;
    case PREVIOUS: choose_page(d, false); break;
    case NEXT: choose_page(d, true); break;
    case NEW: begin_name(d, NAME_FILE, NEW); break;
    case FILE_ACTIONS:
        d->focus = ACTION_SERVER;
        if (!d->remote.connected)
            step_action(d, true);
        break;
    case SAVE: save(d); break;
    case REVERT: revert(d); break;
    case NAME:
    case CREATE: submit_name(d); break;
    case CANCEL: cancel_name(d); break;
    case CHOOSE_EDITOR:
        d->focus = OPEN_WITH;
        open_selected(d, false);
        break;
    case CHOOSE_XEDIT:
        launch_registered_app(d, "xedit.app", "Opened with xedit.", "Could not open xedit.");
        break;
    case CHOOSE_MPV:
        launch_registered_app(d, "mpv.app", "Opened with mpv.", "Could not open mpv.");
        break;
    case CHOOSE_CANCEL: d->focus = OPEN_WITH; break;
    case ACTION_SERVER:
        if (d->remote.connected)
            remote_disconnect(d);
        else
            begin_name(d, NAME_SERVER, FILE_ACTIONS);
        break;
    case ACTION_RENAME: begin_name(d, NAME_RENAME, FILE_ACTIONS); break;
    case ACTION_FOLDER: begin_name(d, NAME_FOLDER, FILE_ACTIONS); break;
    case ACTION_COPY:
    case ACTION_CUT: {
        bool cut = d->focus == ACTION_CUT;
        d->focus = FILES;
        transfer_clipboard_put(d, cut);
        break;
    }
    case ACTION_PASTE:
        d->focus = FILES;
        transfer_clipboard_paste(d);
        break;
    case ACTION_NEW_WINDOW:
        d->focus = FILES;
        transfer_new_window(d);
        break;
    case ACTION_MOVE_TO_TRASH: trash_move(d); break;
    case ACTION_TRASH: trash_open(d); break;
    case TRASH_CANCEL: d->focus = OPEN_WITH; break;
    case TRASH_CONFIRM: trash_empty(d); break;
    default: break;
    }
}

static void next_focus(struct editor *d)
{
    if (d->naming) {
        d->focus = d->focus == CANCEL ? NAME : d->focus + 1;
        return;
    }
    if (choosing_app(d)) {
        do {
            d->focus = d->focus == CHOOSE_CANCEL ? CHOOSE_EDITOR : d->focus + 1;
        } while (!enabled(d, d->focus));
        return;
    }
    if (actions_menu(d)) {
        step_action(d, true);
        return;
    }
    if (trash_confirming(d)) {
        d->focus = d->focus == TRASH_CANCEL ? TRASH_CONFIRM : TRASH_CANCEL;
        return;
    }
    do {
        d->focus = (d->focus + 1) % MAIN_FOCUS_COUNT;
    } while (!enabled(d, d->focus));
}

static void replace_selection(struct editor *d, unsigned from, unsigned to,
                               const char *text, unsigned size)
{
    if (size > TEXT_LIMIT - (d->size - (to - from))) {
        say(d, "This editor supports files up to 48 KiB.", true);
        return;
    }
    if (from != to || size) {
        memmove(d->text + from + size, d->text + to, d->size - to);
        if (size)
            copy(d->text + from, text, size);
        d->size = d->size - (to - from) + size;
        d->caret = from + size;
        if (d->caret && d->caret < d->size &&
            d->text[d->caret - 1] == '\r' && d->text[d->caret] == '\n')
            ++d->caret;
        d->anchor = d->caret;
        d->dirty = true;
        index_lines(d);
        follow_caret(d);
        say(d, d->remote.connected ? "Unsaved changes   Ctrl+S Save" :
               "Unsaved changes   Ctrl+S Save   F2 Rename", false);
    }
}

static bool copy_selection(struct editor *d, unsigned selection)
{
    unsigned from = selection_start(d), size = selection_end(d) - from;
    if (!size || size > SOLIN_CLIPBOARD_TEXT_MAX)
        return false;
    return window_clipboard_copy(d->window, selection, d->text + from, size) >= 0;
}

static void paste(struct editor *d, unsigned selection, unsigned token)
{
    char text[SOLIN_CLIPBOARD_TEXT_MAX];
    long size = window_clipboard_paste(d->window, selection, text, sizeof(text), token);
    d->paste_pending = size == SOLIN_CLIPBOARD_PENDING;
    d->paste_selection = selection;
    if (d->paste_pending) {
        say(d, "Reading clipboard...", false);
        return;
    }
    if (size <= 0) {
        say(d, "No clipboard text available.", true);
        return;
    }
    for (long i = 0; i < size; ++i) {
        unsigned char c = text[i];
        if (c < ' ' && c != '\t' && c != '\n' && c != '\r') {
            say(d, "The clipboard does not contain plain text.", true);
            return;
        }
    }
    replace_selection(d, selection_start(d), selection_end(d), text, size);
}

static bool move_caret(struct editor *d, unsigned key, bool extend)
{
    unsigned caret = d->caret, line = line_at(d, caret);
    if (key == SOLIN_GUI_LEFT) {
        d->caret = !extend && caret != d->anchor ? selection_start(d) :
                   previous_character(d, caret);
    } else if (key == SOLIN_GUI_RIGHT) {
        d->caret = !extend && caret != d->anchor ? selection_end(d) :
                   next_character(d, caret);
    } else if (key == SOLIN_GUI_HOME) {
        d->caret = d->line_starts[line];
    } else if (key == SOLIN_GUI_END) {
        d->caret = line_end(d, line);
    } else if (key == SOLIN_GUI_UP || key == SOLIN_GUI_DOWN) {
        int target = (int)line + (key == SOLIN_GUI_UP ? -1 : 1);
        if (target >= 0 && (unsigned)target < d->line_count)
            d->caret = character_at(d, target, column_at(d, line, caret));
    } else {
        return false;
    }
    if (extend)
        copy_selection(d, SOLIN_CLIPBOARD_PRIMARY);
    else
        d->anchor = d->caret;
    follow_caret(d);
    return true;
}

static bool edit(struct editor *d, unsigned key, unsigned modifiers)
{
    unsigned from = selection_start(d), to = selection_end(d);
    if (modifiers & SOLIN_GUI_MOD_CONTROL) {
        switch (key) {
        case 1: /* Ctrl+A */
            d->anchor = 0;
            d->caret = d->size;
            copy_selection(d, SOLIN_CLIPBOARD_PRIMARY);
            follow_caret(d);
            return true;
        case 3: case 24: /* Ctrl+C and Ctrl+X */
            if (from == to)
                return false;
            if (!copy_selection(d, SOLIN_CLIPBOARD_TEXT)) {
                say(d, "Clipboard supports up to 3 KiB of text.", true);
            } else if (key == 24) {
                replace_selection(d, from, to, NULL, 0);
            } else {
                say(d, "Copied selected text.", false);
            }
            return true;
        case 22: /* Ctrl+V */
            paste(d, SOLIN_CLIPBOARD_TEXT, 0);
            return true;
        }
    }
    if (move_caret(d, key, modifiers & SOLIN_GUI_MOD_SHIFT))
        return true;
    if (key == '\b' || key == SOLIN_GUI_DELETE) {
        if (from == to) {
            if (key == '\b')
                from = previous_character(d, from);
            else
                to = next_character(d, to);
        }
        replace_selection(d, from, to, NULL, 0);
        return true;
    }
    if ((key >= ' ' && key < 127) || key == '\n' || key == '\r') {
        char c = key == '\r' ? '\n' : (char)key;
        replace_selection(d, from, to, &c, 1);
        return true;
    }
    return false;
}

static bool type_name(struct editor *d, unsigned key, unsigned modifiers)
{
    if (key == 1 && (modifiers & SOLIN_GUI_MOD_CONTROL)) {
        d->name_selected = d->name_size != 0;
        return true;
    }
    if (key == SOLIN_GUI_END || key == SOLIN_GUI_RIGHT) {
        d->name_selected = false;
        return true;
    }
    if (key == '\b' || (key == SOLIN_GUI_DELETE && d->name_selected)) {
        if (d->name_selected)
            d->name_size = 0;
        else if (d->name_size) {
            do {
                --d->name_size;
            } while (d->name_size && ((unsigned char)d->name[d->name_size] & 0xc0) == 0x80);
        }
    } else if (key >= ' ' && key < 127) {
        bool server = d->naming == NAME_SERVER;
        unsigned limit = server ? sizeof(d->name) : SOLIN_COMPONENT_MAX;
        if ((!server && key == '/') || (!d->name_selected && d->name_size + 1 >= limit)) {
            say(d, key == '/' ? "Use a name without slashes." : "The name is too long.", true);
            return true;
        }
        if (d->name_selected)
            d->name_size = 0;
        d->name[d->name_size++] = (char)key;
    } else
        return false;
    d->name[d->name_size] = 0;
    d->name_selected = false;
    say(d, name_prompt(d), false);
    return true;
}

static bool rename_shortcut(struct editor *d, const solin_gui_event_t *event)
{
    unsigned modifiers = SOLIN_GUI_MOD_CONTROL | SOLIN_GUI_MOD_ALT | SOLIN_GUI_MOD_SUPER;
    if (event->value != SOLIN_GUI_PRESS || (event->y & modifiers) ||
        d->naming || d->remote.connected || d->remote.pid || d->transfer_conflict.path[0])
        return false;
    if (d->focus != EDITOR && (d->focus != FILES || d->trash_view))
        return false;
    if (!enabled(d, d->focus))
        return false;
    d->paste_pending = d->selecting = false;
    begin_name(d, NAME_RENAME, d->focus);
    return true;
}

static bool keypress(struct editor *d, unsigned key, unsigned modifiers, bool repeat)
{
    d->paste_pending = false;
    if (d->remote.pid)
        return key == SOLIN_GUI_ESCAPE && !repeat && remote_cancel(d);
    if (d->transfer_conflict.path[0])
        return transfer_conflict_key(d, key, repeat);
    if (!d->naming && !choosing_app(d) && !actions_menu(d) && !trash_confirming(d) &&
        transfer_key(d, key, modifiers, repeat))
        return true;
    if (key == '\t') {
        if (repeat)
            return false;
        next_focus(d);
    } else if (d->naming && key == SOLIN_GUI_ESCAPE) {
        cancel_name(d);
    } else if (choosing_app(d) && key == SOLIN_GUI_ESCAPE) {
        d->focus = OPEN_WITH;
    } else if (actions_menu(d) && key == SOLIN_GUI_ESCAPE) {
        d->focus = FILE_ACTIONS;
    } else if (trash_confirming(d) && key == SOLIN_GUI_ESCAPE) {
        d->focus = OPEN_WITH;
    } else if (actions_menu(d) && (key == SOLIN_GUI_UP || key == SOLIN_GUI_DOWN)) {
        step_action(d, key == SOLIN_GUI_DOWN);
    } else if (!d->naming && !choosing_app(d) && !actions_menu(d) && !trash_confirming(d) && key == 19) {
        if (repeat || !enabled(d, SAVE))
            return false;
        save(d);
    } else if (d->focus == EDITOR) {
        return edit(d, key, modifiers);
    } else if (key == '\n' || key == '\r') {
        if (repeat || !enabled(d, d->focus))
            return false;
        activate(d);
    } else if (d->focus == NAME) {
        return type_name(d, key, modifiers);
    } else if (d->focus == FILES && key == SOLIN_GUI_UP) {
        if (d->selected)
            --d->selected;
        else if (d->first_entry)
            choose_page(d, false);
        else
            return false;
        if (d->trash_view)
            say(d, d->trash_origins[d->selected], false);
    } else if (d->focus == FILES && key == SOLIN_GUI_DOWN) {
        if (d->selected + 1 < d->row_count)
            ++d->selected;
        else if (d->more)
            choose_page(d, true);
        else
            return false;
        if (d->trash_view)
            say(d, d->trash_origins[d->selected], false);
    } else
        return false;
    return true;
}

static void place_caret(struct editor *d, int x, int y)
{
    int cell = editor_font(d)->advance;
    unsigned line = min(d->line_count - 1, d->first_line + max(0, y - TEXT_Y + 2) / text_step(d));
    unsigned column = d->first_column + max(0, x - TEXT_X + cell / 2) / cell;
    d->caret = character_at(d, line, column);
    follow_caret(d);
}

static bool click(struct editor *d, int x, int y)
{
    enum focus start = d->naming ? NAME : choosing_app(d) ? CHOOSE_EDITOR : FILES;
    enum focus end = d->naming ? CHOOSE_EDITOR : choosing_app(d) ? CHOOSE_CANCEL + 1 : MAIN_FOCUS_COUNT;
    if (trash_confirming(d)) {
        start = TRASH_CANCEL;
        end = TRASH_CONFIRM + 1;
    }
    if (actions_menu(d)) {
        for (enum focus i = ACTION_SERVER; i <= ACTION_TRASH; ++i) {
            if (!contains(control_rect(d, i), x, y))
                continue;
            if (!enabled(d, i))
                return false;
            d->focus = i;
            activate(d);
            return true;
        }
        d->focus = FILE_ACTIONS;
        return true;
    }
    for (enum focus i = start; i < end; ++i) {
        if (!enabled(d, i) || !contains(control_rect(d, i), x, y))
            continue;
        if (i == FILES) {
            unsigned row = (y - LIST_Y) / LIST_STEP;
            if (row >= d->row_count)
                return false;
            d->selected = row;
            say(d, d->trash_view ? d->trash_origins[row] :
                   d->remote.connected ? "Enter to open from the server" :
                   "Enter to open   F2 Rename   Tab Move Focus", false);
        } else if (i == EDITOR) {
            place_caret(d, x, y);
            d->anchor = d->caret;
            d->selecting = true;
        }
        d->focus = i;
        if (i != FILES && i != EDITOR && i != NAME)
            activate(d);
        return true;
    }
    return false;
}

static bool pointer_event(struct editor *d, const solin_gui_event_t *event)
{
    int x = event->x, y = event->y + TOP;
    if (d->remote.pid)
        return false;
    if (d->transfer_conflict.path[0])
        return event->type == SOLIN_GUI_BUTTON && event->key == SOLIN_GUI_BUTTON_PRIMARY &&
               event->value == SOLIN_GUI_PRESS && transfer_conflict_click(d, x, y);
    if (event->type == SOLIN_GUI_MOTION) {
        if (!d->selecting)
            return false;
        unsigned before = d->caret;
        place_caret(d, x, y);
        return before != d->caret;
    }
    if (event->key == SOLIN_GUI_BUTTON_PRIMARY && event->value == SOLIN_GUI_RELEASE) {
        d->transfer_drag.path[0] = 0;
        if (!d->selecting)
            return false;
        d->selecting = false;
        unsigned before = d->caret;
        place_caret(d, x, y);
        copy_selection(d, SOLIN_CLIPBOARD_PRIMARY);
        return before != d->caret;
    }
    if (event->value != SOLIN_GUI_PRESS)
        return false;
    d->paste_pending = false;
    if (event->key == SOLIN_GUI_BUTTON_PRIMARY) {
        bool redraw = click(d, x, y);
        transfer_drag_start(d, x, y);
        return redraw;
    }
    if (event->key == SOLIN_GUI_BUTTON_MIDDLE && !d->naming && !choosing_app(d) && !actions_menu(d) &&
        !trash_confirming(d) &&
        enabled(d, EDITOR) &&
        contains(control_rect(d, EDITOR), x, y)) {
        d->focus = EDITOR;
        place_caret(d, x, y);
        d->anchor = d->caret;
        paste(d, SOLIN_CLIPBOARD_PRIMARY, 0);
        return true;
    }
    return false;
}

static long wait_event(struct editor *d, solin_gui_event_t *event)
{
    for (;;) {
        if (d->remote.pid) {
            if (remote_poll(d) && !repaint(d))
                return 0;
            long result = window_event_read(d->window, event, false);
            if (result)
                return result;
            if (d->remote.pid)
                process_delay(15);
            continue;
        }
        long child;
        do {
            child = process_wait(0, NULL, SOLIN_WAIT_NOHANG);
        } while (child > 0);
        bool children_running = child == 0;
        long result = window_event_read(d->window, event, !children_running);
        if (result || !children_running)
            return result;
        process_delay(20);
    }
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "--sftp-worker"))
        return sftp_worker(argv[2], argv[3]);
    struct editor *d = &editor;
    d->text_size = desktop_text_size_read();
    bool new_window = argc == 3 && !strcmp(argv[1], "--new-window");
    if (argc == 3 && (new_window || !strcmp(argv[1], "--restore-window")) &&
        argv[2][0] >= '1' && argv[2][0] <= '0' + SOLIN_WINDOW_MAX && !argv[2][1])
        d->files_slot = argv[2][0] - '0';
    d->pixels = user_alloc(SOLIN_DISPLAY_MAX_WIDTH * BAND * sizeof(*d->pixels));
    d->text = user_alloc(TEXT_LIMIT);
    d->saved = user_alloc(TEXT_LIMIT);
    d->scratch = user_alloc(TEXT_LIMIT);
    d->line_starts = user_alloc((TEXT_LIMIT + 1) * sizeof(*d->line_starts));
    if (!d->pixels || !d->text || !d->saved || !d->scratch || !d->line_starts) {
        print("editor: out of memory.\n");
        return 1;
    }
    long window = window_open_resizable(WIDTH, HEIGHT, MIN_WIDTH, MIN_HEIGHT, "Files and Editor");
    if (window <= 0) {
        print("editor: desktop window unavailable.\n");
        return 1;
    }
    d->window = window;
    d->line_starts[0] = 0;
    transfer_call(d, SOLIN_FILES_REGISTER, 0);
    if (new_window && d->files_slot)
        remember_location(d);
    else
        restore_location(d);
    refresh(d);
    if (repaint(d)) {
        solin_gui_event_t event;
        while (wait_event(d, &event) > 0) {
            bool redraw = false;
            for (unsigned n = 1; ; ++n) {
                if (event.type == SOLIN_WINDOW_CLOSE) {
                    if (d->remote.pid) {
                        remote_cancel(d);
                    } else if (can_leave(d)) {
                        window_close(d->window);
                        return 0;
                    }
                    redraw = true;
                } else if (event.type == SOLIN_GUI_BUTTON || event.type == SOLIN_GUI_MOTION) {
                    redraw |= pointer_event(d, &event);
                } else if (event.type == SOLIN_WINDOW_CLIPBOARD) {
                    if (d->paste_pending && event.key == d->paste_selection) {
                        paste(d, event.key, event.value);
                        redraw = true;
                    }
                } else if (event.type == SOLIN_WINDOW_RESIZE) {
                    resize(d, event.x, event.y);
                    redraw = true;
                } else if (event.type == SOLIN_WINDOW_TEXT_SIZE) {
                    if (event.value == DESKTOP_TEXT_COMPACT || event.value == DESKTOP_TEXT_LARGE) {
                        d->text_size = event.value;
                        follow_caret(d);
                        redraw = true;
                    }
                } else if (event.type == SOLIN_WINDOW_FILES_DRAG_END && d->transfer_drag.path[0]) {
                    d->transfer_drag.token = event.value;
                    transfer_call(d, SOLIN_FILES_SEND_DROP, (unsigned long)&d->transfer_drag);
                    d->transfer_drag.path[0] = 0;
                } else if (event.type == SOLIN_WINDOW_FILES_DROP) {
                    transfer_drop(d, &event);
                    redraw = true;
                } else if (event.type == SOLIN_WINDOW_FILES_NEW_FAILED) {
                    say(d, "Could not open a new Files window.", true);
                    redraw = true;
                } else if (event.type == SOLIN_WINDOW_FILES_CHANGED ||
                           (event.type == SOLIN_WINDOW_FOCUS && event.value == SOLIN_GUI_PRESS)) {
                    if (!d->naming && !choosing_app(d) && !actions_menu(d) && !trash_confirming(d)) {
                        refresh(d);
                        redraw = true;
                    }
                } else if (event.type == SOLIN_GUI_KEY && event.value != SOLIN_GUI_RELEASE) {
                    if (event.x == KEY_F2)
                        redraw |= rename_shortcut(d, &event);
                    else if (event.key)
                        redraw |= keypress(d, event.key, event.y, event.value == SOLIN_GUI_REPEAT);
                }
                if (n == EVENT_BATCH || window_event_read(d->window, &event, false) <= 0)
                    break;
            }
            if (redraw && !repaint(d))
                break;
        }
    }
    window_close(d->window);
    return 0;
}
