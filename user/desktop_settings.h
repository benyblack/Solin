#ifndef SOLIN_DESKTOP_SETTINGS_H
#define SOLIN_DESKTOP_SETTINGS_H

#include "api.h"
#include "window_abi.h"
#include <stdbool.h>
#include <string.h>

#define DESKTOP_TEXT_SIZE_PATH "/etc/solin/desktop-text-size"

enum desktop_text_size {
    DESKTOP_TEXT_COMPACT = SOLIN_WINDOW_TEXT_COMPACT,
    DESKTOP_TEXT_LARGE = SOLIN_WINDOW_TEXT_LARGE,
};

static inline enum desktop_text_size desktop_text_size_read(void)
{
    char mode[6];
    if (file_read(DESKTOP_TEXT_SIZE_PATH, mode, sizeof(mode)) == sizeof(mode) &&
        !memcmp(mode, "large\n", sizeof(mode)))
        return DESKTOP_TEXT_LARGE;
    return DESKTOP_TEXT_COMPACT;
}

static inline bool desktop_text_size_write(enum desktop_text_size size)
{
    const char *mode = size == DESKTOP_TEXT_LARGE ? "large\n" : "compact\n";
    unsigned length = strlen(mode);
    return file_write(DESKTOP_TEXT_SIZE_PATH, mode, length, 0) == length;
}

#endif
