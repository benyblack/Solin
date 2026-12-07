#ifndef SOLIN_WINDOW_ABI_H
#define SOLIN_WINDOW_ABI_H

#define SOLIN_SYS_WINDOW 84
#define SOLIN_WINDOW_MAX 3
#define SOLIN_WINDOW_TITLE_MAX 32
/* This pixel leaves the covered pixels visible. All other pixels are XRGB8888. */
#define SOLIN_WINDOW_TRANSPARENT 0xff000000u

#ifndef __ASSEMBLER__
#include "gui_abi.h"

#define SOLIN_WINDOW_BACKING_SIZE \
    (SOLIN_WINDOW_MAX * SOLIN_DISPLAY_WIDTH * SOLIN_DISPLAY_HEIGHT * sizeof(unsigned))

enum solin_window_operation {
    SOLIN_WINDOW_CLAIM,
    SOLIN_WINDOW_OPEN,
    SOLIN_WINDOW_PRESENT,
    SOLIN_WINDOW_EVENT,
    SOLIN_WINDOW_DROP,
    SOLIN_WINDOW_POINTER,
    SOLIN_WINDOW_MANAGER_EVENT,
    SOLIN_WINDOW_MANAGER_PIXELS,
    SOLIN_WINDOW_MANAGER_SEND,
    SOLIN_WINDOW_MANAGER_PLACE,
    SOLIN_WINDOW_MANAGER_RESIZE,
};

enum solin_window_event_type {
    SOLIN_WINDOW_CLOSE = SOLIN_GUI_KEY + 1,
    SOLIN_WINDOW_FOCUS,
    SOLIN_WINDOW_RESIZE, /* x and y are the new content width and height. */
};

enum solin_window_manager_event_type {
    SOLIN_WINDOW_ADDED = 1,
    SOLIN_WINDOW_REMOVED,
    SOLIN_WINDOW_DAMAGE,
    SOLIN_WINDOW_HARDWARE,
};

struct solin_window_open {
    unsigned width, height;
    char title[SOLIN_WINDOW_TITLE_MAX];
};

struct solin_window_position {
    int x, y;
};

struct solin_window_geometry {
    struct solin_window_position position;
    struct solin_display_size size;
};

struct solin_window_pointer {
    int x, y;
    int origin_x, origin_y;
    unsigned buttons;
};

struct solin_window_rect {
    unsigned x, y, width, height;
};

struct solin_window_pixels {
    struct solin_window_rect rect;
    unsigned *pixels;
    unsigned stride;
};

struct solin_window_manager_event {
    unsigned type, id;
    struct solin_window_open window;
    union {
        struct solin_window_rect damage;
        /* Minimum content size on SOLIN_WINDOW_ADDED. Zero means fixed size. */
        struct solin_display_size minimum;
    };
    solin_gui_event_t input;
};

#endif
#endif
