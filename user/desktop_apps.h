#ifndef SOLIN_DESKTOP_APPS_H
#define SOLIN_DESKTOP_APPS_H

#include "api.h"
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define DESKTOP_APPS_DIR "/etc/solin/apps"
#define DESKTOP_APP_NAME_MAX 32

struct desktop_app {
    char text[1024];
    const char *name;
    const char *argv[SOLIN_ARG_MAX];
    unsigned argc;
    bool x11;
};

static inline bool desktop_app_executable(const char *path)
{
    struct solin_file_info_long info;
    return file_stat_long(path, &info, SOLIN_FILE_SELF) == 1 && info.kind == SOLIN_FILE_EXECUTABLE;
}

static inline bool desktop_app_read(const char *entry, struct desktop_app *app)
{
    const char prefix[] = DESKTOP_APPS_DIR "/";
    char path[sizeof(prefix) + SOLIN_COMPONENT_MAX];
    size_t length = strlen(entry);
    if (length <= 4 || length >= SOLIN_COMPONENT_MAX || entry[0] == '.' ||
        strcmp(entry + length - 4, ".app"))
        return false;
    for (size_t i = 0; i < length; ++i)
        if (entry[i] == '/')
            return false;
    memcpy(path, prefix, sizeof(prefix) - 1);
    memcpy(path + sizeof(prefix) - 1, entry, length + 1);

    long size = file_read(path, app->text, sizeof(app->text) - 1);
    if (size <= 0)
        return false;
    app->text[size] = 0;
    const char *lines[SOLIN_ARG_MAX + 2] = {app->text};
    unsigned count = 1;
    for (long i = 0; i < size; ++i) {
        char c = app->text[i];
        if (c == '\0' || c == '\r')
            return false;
        if (c != '\n')
            continue;
        app->text[i] = 0;
        if (i + 1 < size) {
            if (count == SOLIN_ARG_MAX + 2)
                return false;
            lines[count++] = app->text + i + 1;
        }
    }

    if (count < 3 || !lines[0][0] || strlen(lines[0]) >= DESKTOP_APP_NAME_MAX ||
        lines[2][0] != '/' || strlen(lines[2]) >= SOLIN_PATH_MAX)
        return false;
    for (const unsigned char *c = (const unsigned char *)lines[0]; *c; ++c)
        if (*c < ' ' || *c > '~')
            return false;
    app->name = lines[0];
    bool display_argument = !strcmp(lines[1], "x11");
    app->x11 = display_argument || !strcmp(lines[1], "x11-env");
    if (!app->x11 && strcmp(lines[1], "native"))
        return false;
    app->argc = 0;
    app->argv[app->argc++] = lines[2];
    bool explicit_display = false;
    for (unsigned i = 3; display_argument && i < count; ++i)
        if (!strcmp(lines[i], "-display") || !strcmp(lines[i], "--display"))
            explicit_display = true;
    if (display_argument && !explicit_display) {
        app->argv[app->argc++] = "-display";
        app->argv[app->argc++] = "127.0.0.1:0";
    }
    if (count - 3 > SOLIN_ARG_MAX - app->argc || !desktop_app_executable(lines[2]))
        return false;
    for (unsigned i = 3; i < count; ++i)
        app->argv[app->argc++] = lines[i];
    return true;
}

/* X clients connect during startup, so give the desktop's server time to bind. */
static inline bool desktop_xserver_ready(void)
{
    const struct solin_sockaddr_in server = {SOLIN_AF_INET, 6000, SOLIN_INADDR_LOOPBACK};
    for (unsigned attempt = 0; attempt < 20; ++attempt) {
        long fd = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
        if (fd < 0)
            return false;
        long result = connect(fd, &server);
        fd_close(fd);
        if (result == 0)
            return true;
        process_delay(25);
    }
    return false;
}

static inline long desktop_spawn(const char *const args[], unsigned argc, struct solin_spawn_options options)
{
    if (strcmp(args[0], "/bin/mpv"))
        return process_spawn(args[0], argc, args, &options);
    options.flags |= SOLIN_SPAWN_LARGE_PIE;
    long result = process_spawn(args[0], argc, args, &options);
    if (result != SOLIN_PROCESS_GROUP)
        return result;
    options.flags &= ~SOLIN_SPAWN_LARGE_PIE;
    return process_spawn(args[0], argc, args, &options);
}

static inline long desktop_app_spawn(const struct desktop_app *app, const char *document)
{
    const char *args[SOLIN_ARG_MAX];
    unsigned argc = app->argc;
    if (document && (document[0] != '/' || argc == SOLIN_ARG_MAX))
        return SOLIN_PROCESS_ARGUMENTS;
    if (app->x11 && !desktop_xserver_ready())
        return SOLIN_FILE_IO;
    for (unsigned i = 0; i < argc; ++i)
        args[i] = app->argv[i];
    if (document)
        args[argc++] = document;
    const struct solin_spawn_options options = {-1, 1, 2, 0, 0};
    return desktop_spawn(args, argc, options);
}

#endif
