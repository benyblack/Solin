#ifndef SOLIN_WINDOW_ABI_H
#define SOLIN_WINDOW_ABI_H

#define SOLIN_SYS_WINDOW 84
#define SOLIN_WINDOW_MAX 6
#define SOLIN_WINDOW_POPUP_MAX 2
#define SOLIN_WINDOW_TITLE_MAX 32
#define SOLIN_CLIPBOARD_TEXT_MAX 3072
/* This pixel leaves the covered pixels visible. All other pixels are XRGB8888. */
#define SOLIN_WINDOW_TRANSPARENT 0xff000000u
/* MANAGER_PIXELS read mode. A return of 1 guarantees the whole rectangle
   was copied. Otherwise the compositor redraws it from the background. */
#define SOLIN_WINDOW_READ_OPAQUE 1u
/* Preserve the transparency sentinel when reading an uncomposited texture. */
#define SOLIN_WINDOW_READ_RAW 2u

#ifndef __ASSEMBLER__
#include "gui_abi.h"
#include "user_abi.h"

/* Buffer size for callers targeting the original 640x480 display. */
#define SOLIN_WINDOW_BACKING_SIZE \
    (SOLIN_WINDOW_MAX * SOLIN_DISPLAY_WIDTH * SOLIN_DISPLAY_HEIGHT * sizeof(unsigned))

enum solin_window_operation {
    SOLIN_WINDOW_CLAIM,
    SOLIN_WINDOW_OPEN,             /* ID is zero or a solin_window_x11_class tag. */
    SOLIN_WINDOW_PRESENT,
    SOLIN_WINDOW_EVENT,
    SOLIN_WINDOW_DROP,
    SOLIN_WINDOW_POINTER,
    SOLIN_WINDOW_MANAGER_EVENT,    /* a1=1 polls without waiting. */
    SOLIN_WINDOW_MANAGER_PIXELS,
    SOLIN_WINDOW_MANAGER_SEND,
    SOLIN_WINDOW_MANAGER_PLACE,
    SOLIN_WINDOW_MANAGER_RESIZE,
    SOLIN_WINDOW_CLIPBOARD_COPY,   /* Window ID and solin_clipboard_text. */
    SOLIN_WINDOW_CLIPBOARD_PASTE,  /* Window ID (zero for bridge) and solin_clipboard_text. */
    SOLIN_WINDOW_CLIPBOARD_BRIDGE, /* Manager assigns a process as the session's X bridge. */
    SOLIN_WINDOW_CLIPBOARD_STATE,  /* Selection and output solin_clipboard_state. */
    SOLIN_WINDOW_CLIPBOARD_OWNER,  /* Selection, external ownership, unconditional clear. */
    SOLIN_WINDOW_CLIPBOARD_RESULT, /* Bridge supplies a conversion for the pending token. */
    SOLIN_WINDOW_FULLSCREEN,      /* Client requests a fullscreen transition. */
    SOLIN_WINDOW_GPU_AVAILABLE,
    SOLIN_WINDOW_GPU_PUBLISH,
    SOLIN_WINDOW_MANAGER_GPU_ENABLE,
    SOLIN_WINDOW_MANAGER_GPU_SURFACE,
    SOLIN_WINDOW_MANAGER_GPU_INVALIDATE,
    SOLIN_WINDOW_MANAGER_OWNER,    /* a0=0 returns PID, a0=1 returns X11 class; ID zero probes. */
    SOLIN_WINDOW_MANAGER_COMMAND,  /* a0 is a solin_window_command, returns the full argv byte count. */
    SOLIN_WINDOW_FILES,            /* a0 is a solin_window_files_operation. */
    SOLIN_WINDOW_OPEN_POPUP,       /* Parent ID, window request and solin_window_popup. */
    SOLIN_WINDOW_POPUP_GEOMETRY,   /* Popup ID and solin_window_geometry. */
    SOLIN_WINDOW_OPEN_STAGED,      /* Like OPEN, visible on the first committed frame. */
    SOLIN_WINDOW_CONFIGURE,        /* Owner requests a new window content size. */
};

struct solin_window_command {
    char executable[SOLIN_PATH_MAX];
    char argv[SOLIN_PATH_MAX + 32];
};

enum solin_window_x11_class {
    SOLIN_WINDOW_X11_EYES = 1,
    SOLIN_WINDOW_X11_TERM,
    SOLIN_WINDOW_X11_MESSAGE,
    SOLIN_WINDOW_X11_EDIT,
};

enum solin_window_resize_mode {
    SOLIN_WINDOW_RESIZE_NORMAL,
    SOLIN_WINDOW_RESIZE_FULLSCREEN,
    SOLIN_WINDOW_RESIZE_RESTORE,
};

enum solin_window_event_type {
    SOLIN_WINDOW_CLOSE = SOLIN_GUI_KEY + 1,
    SOLIN_WINDOW_FOCUS,
    SOLIN_WINDOW_RESIZE, /* x/y are the new size and value indicates fullscreen. */
    SOLIN_WINDOW_CLIPBOARD, /* key is the selection and value is the transfer token. */
    SOLIN_WINDOW_GPU_LOST, /* Repaint the full window using CPU pixels. */
    SOLIN_WINDOW_FILES_DRAG_END, /* Manager grants a drag from this window to key at x/y. */
    SOLIN_WINDOW_FILES_DROP,
    SOLIN_WINDOW_FILES_CHANGED,
    SOLIN_WINDOW_FILES_NEW_FAILED,
    SOLIN_WINDOW_TEXT_SIZE, /* Desktop preference changed; value is the selected size. */
    SOLIN_WINDOW_POINTER_LEAVE, /* Pointer left the content area. */
};

enum solin_window_text_size {
    SOLIN_WINDOW_TEXT_COMPACT,
    SOLIN_WINDOW_TEXT_LARGE,
};

enum solin_window_files_operation {
    SOLIN_FILES_REGISTER, SOLIN_FILES_NEW, SOLIN_FILES_COPY, SOLIN_FILES_PASTE,
    SOLIN_FILES_CLEAR, SOLIN_FILES_SEND_DROP, SOLIN_FILES_READ_DROP, SOLIN_FILES_CHANGED,
};

struct solin_file_transfer {
    char path[SOLIN_PATH_MAX];
    unsigned move, token;
};

enum solin_clipboard_selection {
    SOLIN_CLIPBOARD_PRIMARY,
    SOLIN_CLIPBOARD_TEXT,
    SOLIN_CLIPBOARD_COUNT,
};

enum solin_clipboard_source {
    SOLIN_CLIPBOARD_EMPTY,
    SOLIN_CLIPBOARD_NATIVE,
    SOLIN_CLIPBOARD_EXTERNAL,
};

enum { SOLIN_CLIPBOARD_PENDING = -4 };

struct solin_clipboard_state {
    unsigned source, owner, transfer, time;
};

struct solin_clipboard_text {
    char *bytes;
    /* A zero token starts a paste. A completion event supplies the token for a second read. */
    unsigned length, selection, token;
};

enum solin_window_manager_event_type {
    SOLIN_WINDOW_ADDED = 1,
    SOLIN_WINDOW_REMOVED,
    SOLIN_WINDOW_DAMAGE,
    SOLIN_WINDOW_HARDWARE,
    SOLIN_WINDOW_FULLSCREEN_REQUEST, /* input.value indicates requested state. */
    SOLIN_WINDOW_MANAGER_GPU_LOST,
    SOLIN_WINDOW_FILES_NEW_REQUEST,
    SOLIN_WINDOW_FILES_DROP_NOTIFY,
    SOLIN_WINDOW_POPUP, /* A popup was opened or its geometry changed. */
    SOLIN_WINDOW_CONFIGURED, /* The owner changed the content size. */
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

struct solin_window_configuration {
    struct solin_display_size size, minimum;
};

struct solin_window_popup {
    unsigned parent;
    struct solin_window_position position;
    unsigned flags;
};

#define SOLIN_POPUP_POINTER_PASSTHROUGH 1u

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

struct solin_window_gpu_image {
    unsigned width, height;
    unsigned capability[4];
};

struct solin_window_gpu_present {
    struct solin_window_gpu_image image;
    struct solin_window_rect damage;
};

struct solin_window_gpu_surface {
    struct solin_window_gpu_image image;
    unsigned source, window;
};

struct solin_window_manager_event {
    unsigned type, id;
    struct solin_window_open window;
    union {
        struct solin_window_rect damage;
        /* Minimum content size on SOLIN_WINDOW_ADDED. Zero means fixed size. */
        struct solin_display_size minimum;
        struct solin_window_popup popup;
    };
    solin_gui_event_t input;
};

#endif
#endif
