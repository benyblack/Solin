#ifndef SOLIN_USER_WINDOW_H
#define SOLIN_USER_WINDOW_H

#include "api.h"
#include "window_abi.h"
#include <stdbool.h>

long window_call(unsigned op, unsigned id, unsigned long a0, unsigned long a1);

static inline long window_open_tagged(unsigned width, unsigned height, unsigned min_width,
                                     unsigned min_height, const char *title, unsigned tag)
{
    struct solin_window_open request = {.width = width, .height = height};
    struct solin_display_size minimum = {min_width, min_height};
    for (unsigned i = 0; i + 1 < sizeof(request.title) && title[i]; ++i)
        request.title[i] = title[i];
    return window_call(SOLIN_WINDOW_OPEN, tag, (unsigned long)&request,
                       min_width || min_height ? (unsigned long)&minimum : 0);
}

static inline long window_open_resizable(unsigned width, unsigned height, unsigned min_width,
                                         unsigned min_height, const char *title)
{
    return window_open_tagged(width, height, min_width, min_height, title, 0);
}

static inline long window_open(unsigned width, unsigned height, const char *title)
{
    return window_open_resizable(width, height, 0, 0, title);
}

/* Stage part of a surface. A commit publishes the entire batch to the compositor.
 * The rectangle may become invalid if a resize occurs before presentation.
 */
static inline long window_present(unsigned id, unsigned x, unsigned y, unsigned width,
                                  unsigned height, const unsigned *pixels, unsigned stride, bool commit)
{
    struct solin_window_pixels request = {{x, y, width, height}, (unsigned *)pixels, stride};
    return window_call(SOLIN_WINDOW_PRESENT, id, (unsigned long)&request, commit);
}

/* Button and motion positions are relative to the window content. */
static inline long window_event_read(unsigned id, solin_gui_event_t *event, bool wait)
{
    return window_call(SOLIN_WINDOW_EVENT, id, (unsigned long)event, wait);
}

static inline long window_close(unsigned id)
{
    return window_call(SOLIN_WINDOW_DROP, id, 0, 0);
}

static inline long window_set_fullscreen(unsigned id, bool enabled)
{
    return window_call(SOLIN_WINDOW_FULLSCREEN, id, enabled, 0);
}

static inline long window_get_pointer(unsigned id, struct solin_window_pointer *out)
{
    return window_call(SOLIN_WINDOW_POINTER, id, (unsigned long)out, 0);
}

static inline long window_clipboard_copy(unsigned id, unsigned selection,
                                         const char *bytes, unsigned length)
{
    struct solin_clipboard_text text = {(char *)bytes, length, selection, 0};
    return window_call(SOLIN_WINDOW_CLIPBOARD_COPY, id, (unsigned long)&text, 0);
}

static inline long window_clipboard_paste(unsigned id, unsigned selection, char *bytes,
                                          unsigned capacity, unsigned token)
{
    struct solin_clipboard_text text = {bytes, capacity, selection, token};
    return window_call(SOLIN_WINDOW_CLIPBOARD_PASTE, id, (unsigned long)&text, 0);
}

#endif
