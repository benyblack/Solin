#ifndef SOLIN_EDITOR_TRASH_H
#define SOLIN_EDITOR_TRASH_H

#define TRASH_PATH "/.trash"

static bool trash_internal(const char *directory, const char *entry)
{
    return !strcmp(directory, "/") && !strcmp(entry, TRASH_PATH + 1);
}

static bool trash_id_valid(const char *id)
{
    if (length(id) != TRASH_ID_SIZE - 1)
        return false;
    for (unsigned i = 0; id[i]; ++i)
        if (!(id[i] >= '0' && id[i] <= '9') && !(id[i] >= 'a' && id[i] <= 'f'))
            return false;
    return true;
}

static bool trash_origin_valid(const char *origin)
{
    if (*origin++ != '/')
        return false;
    for (unsigned index = 0; ; ++index) {
        unsigned size = 0;
        while (origin[size] && origin[size] != '/')
            ++size;
        if (!size || size >= SOLIN_COMPONENT_MAX || (size == 1 && origin[0] == '.') ||
            (size == 2 && origin[0] == '.' && origin[1] == '.') ||
            (!index && size == sizeof(TRASH_PATH) - 2 && !memcmp(origin, TRASH_PATH + 1, size)))
            return false;
        if (!origin[size])
            return true;
        origin += size + 1;
    }
}

static bool trash_origin(const char *envelope, char origin[SOLIN_PATH_MAX])
{
    char path[SOLIN_PATH_MAX];
    join_path(envelope, "origin", path);
    long size = file_read(path, origin, SOLIN_PATH_MAX - 1);
    if (size <= 1 || origin[0] != '/')
        return false;
    for (long i = 0; i < size; ++i)
        if (!origin[i])
            return false;
    origin[size] = 0;
    return trash_origin_valid(origin);
}

enum trash_state { TRASH_INCOMPLETE, TRASH_AVAILABLE, TRASH_PURGING };

static long trash_state(const char *envelope, struct solin_file_info_long *item)
{
    struct solin_file_info_long child;
    enum trash_state state = TRASH_INCOMPLETE;
    long result;
    /* Directory enumeration sees symlinks themselves, including broken ones. */
    for (unsigned i = 0; (result = file_stat_long(envelope, &child, i)) > 0; ++i) {
        if (!strcmp(child.name, "origin")) {
            if (child.kind != SOLIN_FILE_DATA)
                return SOLIN_FILE_INVALID;
            continue;
        }
        bool available = !strcmp(child.name, "item");
        if (state != TRASH_INCOMPLETE || (!available && strcmp(child.name, "purging")))
            return SOLIN_FILE_INVALID;
        state = available ? TRASH_AVAILABLE : TRASH_PURGING;
        item->kind = child.kind;
    }
    return result < 0 ? result : state;
}

static void trash_refresh(struct editor *d)
{
    struct solin_file_info_long entry, item;
    char envelope[SOLIN_PATH_MAX], origin[SOLIN_PATH_MAX];
    unsigned seen = 0;
    long result;
    bool unreadable = false;
    d->row_count = 0;
    d->more = d->trash_pending = false;
    for (unsigned i = 0; (result = file_stat_long(TRASH_PATH, &entry, i)) > 0; ++i) {
        if (entry.kind != SOLIN_FILE_DIRECTORY || !trash_id_valid(entry.name)) {
            unreadable = true;
            continue;
        }
        join_path(TRASH_PATH, entry.name, envelope);
        long state = trash_state(envelope, &item);
        if (state == SOLIN_FILE_MISSING)
            continue;
        if (state == TRASH_INCOMPLETE || state == TRASH_PURGING) {
            d->trash_pending = true;
            continue;
        }
        if (state < 0 || !trash_origin(envelope, origin)) {
            unreadable = true;
            continue;
        }
        d->trash_pending = true;
        if (seen++ < d->first_entry)
            continue;
        if (d->row_count == list_rows(d)) {
            d->more = true;
            break;
        }
        unsigned row = d->row_count++;
        const char *name = base_name(origin);
        copy(d->rows[row].name, name, length(name) + 1);
        d->rows[row].kind = item.kind;
        copy(d->trash_ids[row], entry.name, TRASH_ID_SIZE);
        copy(d->trash_origins[row], origin, length(origin) + 1);
    }
    if (d->selected >= d->row_count)
        d->selected = d->row_count ? d->row_count - 1 : 0;
    if (result < 0 && result != SOLIN_FILE_MISSING)
        file_error(d, result);
    else if (unreadable)
        say(d, "An item in Trash could not be read.", true);
}

static void trash_open(struct editor *d)
{
    d->trash_view = true;
    d->first_entry = d->selected = 0;
    d->focus = FILES;
    say(d, "Choose an item to restore.", false);
    refresh(d);
}

static void trash_close(struct editor *d)
{
    d->trash_view = false;
    d->first_entry = d->selected = 0;
    d->focus = FILES;
    say(d, "Enter to open   Tab to move focus", false);
    refresh(d);
}

static long trash_clean_envelope(const char *envelope)
{
    char path[SOLIN_PATH_MAX];
    join_path(envelope, "origin", path);
    long result = file_remove(path);
    if (result < 0 && result != SOLIN_FILE_MISSING)
        return result;
    return file_remove(envelope);
}

static long trash_reserve(const struct editor *d, char envelope[SOLIN_PATH_MAX],
                          const char *reclaim)
{
    const char hex[] = "0123456789abcdef";
    unsigned long time = system_uptime_ms();
    for (unsigned tries = 0; tries < 64; ++tries) {
        /* Each window owns a distinct ID range while running. */
        unsigned long value = (time + tries) << 32 | d->window;
        char id[TRASH_ID_SIZE];
        for (unsigned i = 0; i < TRASH_ID_SIZE - 1; ++i)
            id[TRASH_ID_SIZE - 2 - i] = hex[(value >> (4 * i)) & 15u];
        id[TRASH_ID_SIZE - 1] = 0;
        join_path(TRASH_PATH, id, envelope);
        long result = reclaim ? file_rename_if(reclaim, envelope, NULL, 0) : file_mkdir(envelope);
        if (result != SOLIN_FILE_EXISTS && result != SOLIN_FILE_CHANGED)
            return result;
    }
    return SOLIN_FILE_EXISTS;
}

static long trash_store(const struct editor *d, const char *source)
{
    long result = file_mkdir(TRASH_PATH);
    if (result < 0 && result != SOLIN_FILE_EXISTS)
        return result;
    char envelope[SOLIN_PATH_MAX], path[SOLIN_PATH_MAX];
    result = trash_reserve(d, envelope, NULL);
    if (result < 0)
        return result;
    /* Publish the original path before moving the payload in one namespace
       commit. Incomplete envelopes never hide the source or appear in Trash. */
    join_path(envelope, "origin", path);
    result = file_write(path, source, length(source), 0);
    if (result >= 0) {
        join_path(envelope, "item", path);
        result = file_rename_if(source, path, NULL, 0);
    }
    if (result < 0)
        trash_clean_envelope(envelope);
    return result;
}

static void trash_move(struct editor *d)
{
    d->focus = FILES;
    if (d->selected >= d->row_count)
        return;
    char source[SOLIN_PATH_MAX];
    if (!join_path(d->directory, d->rows[d->selected].name, source)) {
        file_error(d, SOLIN_FILE_NAME_TOO_LONG);
        return;
    }
    if (!trash_origin_valid(source)) {
        file_error(d, SOLIN_FILE_INVALID);
        return;
    }
    unsigned prefix = length(source);
    bool document_moved = length(d->document) >= prefix &&
        !memcmp(d->document, source, prefix) &&
        (!d->document[prefix] || d->document[prefix] == '/');
    if (document_moved && !can_leave(d))
        return;
    long result = trash_store(d, source);
    if (result < 0) {
        file_error(d, result);
        return;
    }
    if (document_moved) {
        set_document(d, "", 0);
        remember_document(d);
        d->focus = FILES;
    }
    refresh(d);
    window_call(SOLIN_WINDOW_FILES, d->window, SOLIN_FILES_CHANGED, 0);
    say(d, "Moved to Trash.", false);
}

static void trash_restore(struct editor *d)
{
    if (d->selected >= d->row_count)
        return;
    char envelope[SOLIN_PATH_MAX], item[SOLIN_PATH_MAX], origin[SOLIN_PATH_MAX];
    join_path(TRASH_PATH, d->trash_ids[d->selected], envelope);
    if (!trash_origin(envelope, origin) || strcmp(origin, d->trash_origins[d->selected])) {
        refresh(d);
        say(d, "The Trash item changed.", true);
        return;
    }
    join_path(envelope, "item", item);
    long result = file_rename_if(item, origin, NULL, 0);
    bool conflict = result == SOLIN_FILE_CHANGED;
    const char *name = base_name(origin);
    unsigned prefix = name - origin;
    char alternate[SOLIN_PATH_MAX];
    copy(alternate, origin, prefix);
    bool directory = d->rows[d->selected].kind == SOLIN_FILE_DIRECTORY;
    for (unsigned number = 1; number <= 2048 && result == SOLIN_FILE_CHANGED; ++number) {
        char renamed[SOLIN_COMPONENT_MAX];
        unsigned capacity = min(sizeof(renamed), SOLIN_PATH_MAX - prefix);
        if (!transfer_alternate_name(name, "restored", number, directory, renamed, capacity)) {
            result = SOLIN_FILE_NAME_TOO_LONG;
            break;
        }
        copy(alternate + prefix, renamed, length(renamed) + 1);
        result = file_rename_if(item, alternate, NULL, 0);
    }
    if (result < 0) {
        if (result == SOLIN_FILE_PARENT_MISSING)
            say(d, "The original folder is missing.", true);
        else
            file_error(d, result);
        return;
    }
    trash_clean_envelope(envelope);
    d->first_entry = d->selected = 0;
    d->focus = FILES;
    refresh(d);
    window_call(SOLIN_WINDOW_FILES, d->window, SOLIN_FILES_CHANGED, 0);
    say(d, conflict ? "Restored beside the existing item." : "Restored to the original location.", false);
}

static long trash_purge_tree(const char *path)
{
    char previous[SOLIN_PATH_MAX];
    long result = getcwd(previous, sizeof(previous));
    if (result < 0)
        return result;
    result = chdir(path);
    if (result < 0)
        return result;
    /* Use directory-relative lookups so long descendant paths remain usable. */
    unsigned depth = 0;
    for (;;) {
        struct solin_file_info_long entry;
        result = file_stat_long(".", &entry, 0);
        if (result < 0)
            break;
        if (!result) {
            if (!depth)
                break;
            result = file_stat_long(".", &entry, SOLIN_FILE_SELF);
            if (result < 0)
                break;
            result = chdir("..");
            if (result < 0)
                break;
            --depth;
            result = file_remove(entry.name);
        } else if (entry.kind == SOLIN_FILE_DIRECTORY) {
            result = chdir(entry.name);
            if (result == 0)
                ++depth;
        } else {
            result = file_remove(entry.name);
        }
        if (result < 0)
            break;
    }
    if (chdir(previous) < 0)
        chdir("/");
    return result < 0 ? result : file_remove(path);
}

static long trash_purge(const char *envelope, enum trash_state state, unsigned kind)
{
    char item[SOLIN_PATH_MAX], purging[SOLIN_PATH_MAX];
    join_path(envelope, "purging", purging);
    /* Once acknowledged, hide the payload with a single rename before deleting
       children. A power cut leaves a purge to finish, never a partial restore. */
    if (state == TRASH_AVAILABLE) {
        join_path(envelope, "item", item);
        long result = file_rename_if(item, purging, NULL, 0);
        if (result < 0)
            return result;
    }
    long result = kind == SOLIN_FILE_DIRECTORY ? trash_purge_tree(purging) : file_remove(purging);
    return result < 0 ? result : trash_clean_envelope(envelope);
}

static long trash_reclaim(const struct editor *d, const char *envelope)
{
    long result = file_remove(envelope);
    if (result != SOLIN_FILE_NOT_EMPTY)
        return result;
    char claimed[SOLIN_PATH_MAX];
    /* A writer uses the original pathname. Claim an incomplete reservation
       before deleting metadata and check again for a committed payload. */
    result = trash_reserve(d, claimed, envelope);
    if (result < 0)
        return result;
    struct solin_file_info_long item;
    long state = trash_state(claimed, &item);
    if (state != TRASH_INCOMPLETE)
        return state < 0 ? state : SOLIN_FILE_CHANGED;
    return trash_clean_envelope(claimed);
}

static void trash_empty(struct editor *d)
{
    struct solin_file_info_long entry, item;
    char envelope[SOLIN_PATH_MAX], origin[SOLIN_PATH_MAX];
    long result;
    unsigned i = 0;
    bool unreadable = false, changed = false;
    while ((result = file_stat_long(TRASH_PATH, &entry, i)) > 0) {
        if (entry.kind != SOLIN_FILE_DIRECTORY || !trash_id_valid(entry.name)) {
            unreadable = true;
            ++i;
            continue;
        }
        join_path(TRASH_PATH, entry.name, envelope);
        long state = trash_state(envelope, &item);
        if (state == SOLIN_FILE_MISSING)
            continue;
        if (state < 0 || (state == TRASH_AVAILABLE && !trash_origin(envelope, origin))) {
            unreadable = true;
            ++i;
            continue;
        }
        result = state == TRASH_INCOMPLETE ? trash_reclaim(d, envelope) :
                 trash_purge(envelope, state, item.kind);
        if (result == SOLIN_FILE_CHANGED) {
            changed = true;
            ++i;
            continue;
        }
        if (result == SOLIN_FILE_MISSING)
            continue;
        if (result < 0)
            break;
    }
    d->first_entry = d->selected = 0;
    d->focus = FILES;
    refresh(d);
    window_call(SOLIN_WINDOW_FILES, d->window, SOLIN_FILES_CHANGED, 0);
    if (result < 0 && result != SOLIN_FILE_MISSING)
        file_error(d, result);
    else if (unreadable)
        say(d, "An item in Trash could not be read.", true);
    else if (changed)
        say(d, "Trash changed. Review it and try again.", true);
    else
        say(d, "Trash is empty.", false);
}

static void draw_trash_confirmation(struct editor *d)
{
    struct rect cancel = control_rect(d, TRASH_CANCEL);
    struct rect dialog = {cancel.x - 17, cancel.y - 72, 422, 122};
    const struct native_font *font = editor_font(d), *small = small_font(d);
    fill(d, (struct rect){dialog.x + 6, dialog.y + 7, dialog.w, dialog.h}, EDGE);
    fill(d, dialog, PAPER);
    border(d, dialog, 2, ACCENT);
    label(d, cancel.x, dialog.y + 17, "Empty Trash?", font, INK, 388);
    label(d, cancel.x, dialog.y + 17 + (int)font->height + 5,
          "Permanently delete all items in Trash?", small, MUTED, 388);
    button(d, TRASH_CANCEL, "Cancel", false);
    button(d, TRASH_CONFIRM, "Empty Trash", true);
}

#endif
