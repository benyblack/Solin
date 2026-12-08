#ifndef SOLIN_EDITOR_TRANSFER_H
#define SOLIN_EDITOR_TRANSFER_H

static bool transfer_selected(const struct editor *d)
{
    return !d->remote.connected && !d->trash_view && d->selected < d->row_count;
}

static bool transfer_source(const struct editor *d, struct solin_file_transfer *transfer)
{
    return transfer_selected(d) && join_path(d->directory, d->rows[d->selected].name, transfer->path);
}

static long transfer_call(const struct editor *d, unsigned operation, unsigned long value)
{
    return window_call(SOLIN_WINDOW_FILES, d->window, operation, value);
}

static void transfer_new_window(struct editor *d)
{
    if (transfer_call(d, SOLIN_FILES_NEW, 0) < 0)
        say(d, "Could not open a new Files window.", true);
}

static void transfer_clipboard_put(struct editor *d, bool move)
{
    struct solin_file_transfer transfer = {.move = move};
    if (!transfer_source(d, &transfer)) {
        say(d, "Select a file or folder first.", true);
        return;
    }
    if (transfer_call(d, SOLIN_FILES_COPY, (unsigned long)&transfer) < 0) {
        say(d, "Could not set the Files clipboard.", true);
    } else {
        say(d, move ? "Cut. Paste in the destination folder." :
                      "Copied. Paste in the destination folder.", false);
    }
}

static long transfer_apply(const struct solin_file_transfer *transfer, const char *path)
{
    if (transfer->move) {
        long result = file_rename_if(transfer->path, path, NULL, 0);
        return result == SOLIN_FILE_CHANGED ? SOLIN_FILE_EXISTS : result;
    }
    return file_copy(transfer->path, path);
}

static void transfer_finished(struct editor *d, const struct solin_file_transfer *transfer,
                              const char *directory, const char *path)
{
    if (transfer->move && transfer->token)
        transfer_call(d, SOLIN_FILES_CLEAR, transfer->token);
    if (!strcmp(directory, d->directory))
        reveal_entry(d, base_name(path));
    else
        refresh(d);
    d->focus = FILES;
    say(d, transfer->move ? "Moved file." : "Copied file.", false);
    transfer_call(d, SOLIN_FILES_CHANGED, 0);
}

static void transfer_start(struct editor *d, const struct solin_file_transfer *transfer,
                           const char *directory)
{
    char path[SOLIN_PATH_MAX];
    const char *name = base_name(transfer->path);
    if (trash_internal(directory, name)) {
        say(d, "This name is reserved for Trash.", true);
        return;
    }
    if (!join_path(directory, name, path)) {
        file_error(d, SOLIN_FILE_NAME_TOO_LONG);
        return;
    }
    if (transfer->move && !strcmp(path, transfer->path)) {
        say(d, "This item is already in this folder.", true);
        return;
    }
    long result = transfer_apply(transfer, path);
    if (result == SOLIN_FILE_EXISTS) {
        d->transfer_conflict = *transfer;
        copy(d->transfer_destination, directory, length(directory) + 1);
        d->transfer_keep_both = false;
    } else if (result < 0) {
        file_error(d, result);
    } else {
        transfer_finished(d, transfer, directory, path);
    }
}

static void transfer_clipboard_paste(struct editor *d)
{
    if (d->trash_view) {
        say(d, "Open a folder outside Trash to paste.", true);
        return;
    }
    struct solin_file_transfer transfer;
    if (transfer_call(d, SOLIN_FILES_PASTE, (unsigned long)&transfer) <= 0) {
        say(d, "No file or folder on the Files clipboard.", true);
        return;
    }
    transfer_start(d, &transfer, d->directory);
}

static bool transfer_alternate_name(const char *name, const char *suffix, unsigned number,
                                    bool directory, char *out, unsigned capacity)
{
    if (!name[0])
        return false;
    const char *ext = name + length(name);
    if (!directory)
        for (const char *p = name + 1; *p; ++p)
            if (*p == '.' && p[1])
                ext = p;
    char digits[10];
    unsigned count = 0;
    if (number > 1) {
        do {
            digits[count++] = '0' + number % 10;
            number /= 10;
        } while (number);
    }
    unsigned suffix_size = length(suffix);
    unsigned tail = 3 + suffix_size + (count ? count + 1 : 0);
    unsigned extension = length(ext);
    if (capacity <= tail + 1)
        return false;
    if (capacity <= tail + extension + 1) {
        ext += extension;
        extension = 0;
    }
    unsigned stem = min(ext - name, capacity - tail - extension - 1);
    copy(out, name, stem);
    char *end = out + stem;
    *end++ = ' ';
    *end++ = '(';
    copy(end, suffix, suffix_size);
    end += suffix_size;
    if (count) {
        *end++ = ' ';
        do {
            *end++ = digits[--count];
        } while (count);
    }
    *end++ = ')';
    copy(end, ext, extension + 1);
    return true;
}

static void transfer_resolve(struct editor *d, bool keep_both)
{
    struct solin_file_transfer transfer = d->transfer_conflict;
    d->transfer_conflict.path[0] = 0;
    if (!keep_both) {
        say(d, "Transfer canceled.", false);
        return;
    }
    struct solin_file_info_long info;
    long result = file_stat_long(transfer.path, &info, SOLIN_FILE_SELF);
    if (result < 0) {
        file_error(d, result);
        return;
    }
    const char *directory = d->transfer_destination;
    char name[SOLIN_COMPONENT_MAX], path[SOLIN_PATH_MAX];
    unsigned capacity = min(sizeof(name), SOLIN_PATH_MAX - length(directory) - (directory[1] != 0));
    result = SOLIN_FILE_EXISTS;
    for (unsigned i = 1; i <= 2048 && result == SOLIN_FILE_EXISTS; ++i) {
        if (!transfer_alternate_name(base_name(transfer.path), "copy", i,
                                     info.kind == SOLIN_FILE_DIRECTORY, name, capacity) ||
            !join_path(directory, name, path)) {
            file_error(d, SOLIN_FILE_NAME_TOO_LONG);
            return;
        }
        result = transfer_apply(&transfer, path);
    }
    if (result < 0)
        file_error(d, result);
    else
        transfer_finished(d, &transfer, directory, path);
}

static bool transfer_key(struct editor *d, unsigned key, unsigned modifiers, bool repeat)
{
    if (d->remote.connected || repeat || !(modifiers & SOLIN_GUI_MOD_CONTROL))
        return false;
    if (key == 14) {
        transfer_new_window(d);
        return true;
    }
    if (d->focus != FILES && d->focus != OPEN && d->focus != FILE_ACTIONS)
        return false;
    switch (key) {
    case 3: case 24:
        transfer_clipboard_put(d, key == 24);
        return true;
    case 22:
        transfer_clipboard_paste(d);
        return true;
    default:
        return false;
    }
}

static void transfer_drag_start(struct editor *d, int x, int y)
{
    d->transfer_drag = (struct solin_file_transfer){.move = true};
    if (!d->naming && !choosing_app(d) && !actions_menu(d) && !trash_confirming(d) && d->focus == FILES &&
        contains(control_rect(d, FILES), x, y) && (unsigned)((y - LIST_Y) / LIST_STEP) < d->row_count)
        transfer_source(d, &d->transfer_drag);
}

static void transfer_drop(struct editor *d, const solin_gui_event_t *event)
{
    struct solin_file_transfer transfer;
    if (transfer_call(d, SOLIN_FILES_READ_DROP, (unsigned long)&transfer) <= 0 ||
        d->naming || choosing_app(d) || actions_menu(d) || trash_confirming(d) ||
        d->transfer_conflict.path[0] || d->trash_view || d->remote.connected || d->remote.pid)
        return;
    int x = event->x, y = event->y + TOP;
    const struct rect files = {DESKTOP_FILES_PANEL_X, TOP,
        DESKTOP_FILES_PANEL_RIGHT - DESKTOP_FILES_PANEL_X, d->height - DESKTOP_FILES_PANEL_BOTTOM};
    if (!contains(files, x, y))
        return;
    char folder[SOLIN_PATH_MAX];
    const char *destination = d->directory;
    if (contains(control_rect(d, FILES), x, y)) {
        unsigned row = (y - LIST_Y) / LIST_STEP;
        if (row < d->row_count && d->rows[row].kind == SOLIN_FILE_DIRECTORY) {
            if (!join_path(d->directory, d->rows[row].name, folder)) {
                file_error(d, SOLIN_FILE_NAME_TOO_LONG);
                return;
            }
            destination = folder;
        }
    }
    transfer_start(d, &transfer, destination);
}

static struct rect conflict_panel(const struct editor *d)
{
    int height = d->text_size == DESKTOP_TEXT_LARGE ? 160 : 140;
    return (struct rect){(d->width - 422) / 2, TOP + (d->height - height) / 2, 422, height};
}

static const char *const conflict_buttons[] = {"Cancel", "Keep Both"};

static struct rect conflict_button(const struct editor *d, bool keep_both)
{
    struct rect panel = conflict_panel(d);
    const struct native_font *font = editor_font(d);
    int keep_width = max(140, label_width(font, conflict_buttons[1]) + 26);
    int cancel_width = max(98, label_width(font, conflict_buttons[0]) + 26);
    int height = d->text_size == DESKTOP_TEXT_LARGE ? (int)font->height + 16 : 30;
    int x = panel.x + panel.w - 17 - keep_width;
    return (struct rect){keep_both ? x : x - 11 - cancel_width, panel.y + panel.h - 18 - height,
                         keep_both ? keep_width : cancel_width, height};
}

static void draw_transfer_conflict(struct editor *d)
{
    struct rect panel = conflict_panel(d);
    const struct native_font *font = editor_font(d), *small = small_font(d);
    int width = panel.w - 34;
    fill(d, (struct rect){panel.x + 6, panel.y + 7, panel.w, panel.h}, EDGE);
    fill(d, panel, PAPER);
    border(d, panel, 2, ACCENT);
    int y = panel.y + 17;
    label(d, panel.x + 17, y, "Destination name exists", font, INK, width);
    y += font->height + 7;
    label(d, panel.x + 17, y, base_name(d->transfer_conflict.path), font, MUTED, width);
    y += font->height + 6;
    label(d, panel.x + 17, y, "Keep both files or cancel the transfer.", small, MUTED, width);
    for (unsigned i = 0; i < 2; ++i) {
        struct rect r = conflict_button(d, i);
        bool active = d->transfer_keep_both == (bool)i;
        fill(d, r, active ? ACCENT : PAPER);
        border(d, r, 1, active ? ACCENT : EDGE);
        int y = r.y + (r.h - (int)font->height) / 2;
        label(d, r.x + 13, y, conflict_buttons[i], font, active ? PAPER : INK, r.w - 26);
    }
}

static bool transfer_conflict_key(struct editor *d, unsigned key, bool repeat)
{
    if (repeat)
        return false;
    if (key == SOLIN_GUI_ESCAPE)
        transfer_resolve(d, false);
    else if (key == '\n' || key == '\r')
        transfer_resolve(d, d->transfer_keep_both);
    else if (key == '\t' || key == SOLIN_GUI_LEFT || key == SOLIN_GUI_RIGHT)
        d->transfer_keep_both = !d->transfer_keep_both;
    else
        return false;
    return true;
}

static bool transfer_conflict_click(struct editor *d, int x, int y)
{
    for (unsigned i = 0; i < 2; ++i)
        if (contains(conflict_button(d, i), x, y)) {
            transfer_resolve(d, i);
            return true;
        }
    return false;
}

#endif
