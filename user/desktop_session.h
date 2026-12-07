#ifndef SOLIN_DESKTOP_SESSION_H
#define SOLIN_DESKTOP_SESSION_H

#include "desktop_apps.h"
#include "window_abi.h"
#include <stdint.h>

#define DESKTOP_SESSION_PATH "/etc/solin/desktop-session"
#define DESKTOP_DOCUMENT_PATH "/etc/solin/editor-document"
#define DESKTOP_SESSION_VERSION 2

enum desktop_session_app {
    SESSION_REGISTERED, SESSION_EDITOR, SESSION_TERMINAL, SESSION_XEYES,
    SESSION_TRIANGLE, SESSION_CHECKER, SESSION_BREAKOUT, SESSION_MOVIE, SESSION_APP_COUNT,
};

enum desktop_session_flags { SESSION_MINIMIZED = 1, SESSION_MAXIMIZED = 2 };

struct desktop_session_launch {
    unsigned app, fingerprint;
    union {
        char entry[SOLIN_COMPONENT_MAX];
        char document[SOLIN_PATH_MAX];
    };
};

struct desktop_session_window {
    struct desktop_session_launch launch;
    int x, y;
    unsigned width, height, flags;
};

struct desktop_session {
    unsigned version, count, focus, display_width, display_height;
    struct desktop_session_window windows[SOLIN_WINDOW_MAX];
    unsigned checksum;
};

static inline unsigned desktop_session_hash(unsigned hash, const void *bytes, size_t size)
{
    const unsigned char *p = bytes;
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ p[i]) * UINT32_C(16777619);
    return hash;
}

static inline unsigned desktop_session_fingerprint(const struct desktop_app *app)
{
    unsigned hash = UINT32_C(2166136261);
    for (unsigned i = 0; i < app->argc; ++i)
        hash = desktop_session_hash(hash, app->argv[i], strlen(app->argv[i]) + 1);
    return hash;
}

static inline unsigned desktop_session_checksum(const struct desktop_session *session)
{
    return desktop_session_hash(UINT32_C(2166136261), session,
                                offsetof(struct desktop_session, checksum));
}

static inline bool desktop_session_read(struct desktop_session *session)
{
    if (file_read(DESKTOP_SESSION_PATH, session, sizeof(*session)) != sizeof(*session) ||
        session->version != DESKTOP_SESSION_VERSION || session->count > SOLIN_WINDOW_MAX ||
        session->focus > session->count ||
        !session->display_width || session->display_width > SOLIN_DISPLAY_MAX_WIDTH ||
        !session->display_height || session->display_height > SOLIN_DISPLAY_MAX_HEIGHT ||
        session->checksum != desktop_session_checksum(session))
        return false;
    for (unsigned i = 0; i < session->count; ++i) {
        const struct desktop_session_window *w = &session->windows[i];
        if (w->launch.app >= SESSION_APP_COUNT ||
            (!w->launch.app && (!w->launch.entry[0] || w->launch.entry[SOLIN_COMPONENT_MAX - 1])) ||
            (w->launch.app == SESSION_MOVIE && (w->launch.document[0] != '/' ||
                                                w->launch.document[SOLIN_PATH_MAX - 1])) ||
            !w->width || w->width > SOLIN_DISPLAY_MAX_WIDTH ||
            !w->height || w->height > SOLIN_DISPLAY_MAX_HEIGHT ||
            w->x < -SOLIN_DISPLAY_MAX_WIDTH || w->x > SOLIN_DISPLAY_MAX_WIDTH ||
            w->y < 0 || w->y > SOLIN_DISPLAY_MAX_HEIGHT ||
            (w->flags & ~(SESSION_MINIMIZED | SESSION_MAXIMIZED)))
            return false;
    }
    return true;
}

#endif
