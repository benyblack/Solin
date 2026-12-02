#ifndef SOLIN_PACKAGE_PATHS_H
#define SOLIN_PACKAGE_PATHS_H

#include <stdbool.h>
#include "user_abi.h"

static inline bool solin_pkg_path_valid(const char *path, bool executable)
{
    const char *prefix = executable ? "/bin/" : "/share/";
    unsigned pos = 0;
    while (*prefix)
        if (path[pos++] != *prefix++)
            return false;
    unsigned component = 0;
    for (; pos < SOLIN_PATH_MAX; ++pos) {
        char c = path[pos];
        if (!c)
            return component != 0;
        if (c == '/' && !executable && component) {
            component = 0;
            continue;
        }
        bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                     (!executable && c >= 'A' && c <= 'Z');
        if (!alnum && !(component && (c == '-' || c == '_' || (!executable && c == '.'))))
            return false;
        if (++component >= SOLIN_NAME_MAX)
            return false;
    }
    return false;
}
#endif
