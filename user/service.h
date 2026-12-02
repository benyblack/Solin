#ifndef SOLIN_SERVICE_H
#define SOLIN_SERVICE_H

#include "api.h"
#include "package_paths.h"
#include "socket-tools.h"
#include <string.h>

#define SVC_DEFINITION_DIR "/share/services"
#define SVC_ENABLED_DIR "/etc/services"
#define SVC_DEFINITION_SUFFIX ".svc"

struct svc_definition {
    unsigned argc;
    const char *argv[SOLIN_ARG_MAX];
    bool restart_on_failure;
    const char *health_port;
    const char *health_path;
    const char *health_expected;
    char text[1024];
};

static inline bool svc_name_valid(const char *name)
{
    for (unsigned i = 0; i <= SOLIN_NAME_MAX - sizeof(SVC_DEFINITION_SUFFIX); ++i) {
        char ch = name[i];
        if (!ch)
            return i != 0;
        bool alnum = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
        if (!alnum && !(i && (ch == '-' || ch == '_')))
            return false;
    }
    return false;
}

static inline bool svc_definition_name(char *entry)
{
    size_t length = strlen(entry);
    size_t suffix = sizeof(SVC_DEFINITION_SUFFIX) - 1;
    if (length <= suffix || strcmp(entry + length - suffix, SVC_DEFINITION_SUFFIX))
        return false;
    entry[length - suffix] = '\0';
    if (svc_name_valid(entry))
        return true;
    entry[length - suffix] = '.';
    return false;
}

static inline void svc_definition_path(char path[SOLIN_PATH_MAX], const char *name)
{
    size_t length = strlen(name);
    memcpy(path, SVC_DEFINITION_DIR "/", sizeof(SVC_DEFINITION_DIR));
    memcpy(path + sizeof(SVC_DEFINITION_DIR), name, length);
    memcpy(path + sizeof(SVC_DEFINITION_DIR) + length, SVC_DEFINITION_SUFFIX,
           sizeof(SVC_DEFINITION_SUFFIX));
}

static inline void svc_enabled_path(char path[SOLIN_PATH_MAX], const char *name)
{
    memcpy(path, SVC_ENABLED_DIR "/", sizeof(SVC_ENABLED_DIR));
    memcpy(path + sizeof(SVC_ENABLED_DIR), name, strlen(name) + 1);
}

static inline bool svc_enabled(const char *name)
{
    if (!svc_name_valid(name))
        return false;
    char path[SOLIN_PATH_MAX];
    svc_enabled_path(path, name);
    struct solin_file_info info;
    return file_stat(path, &info, SOLIN_FILE_SELF) == 1 &&
           info.kind == SOLIN_FILE_DATA && !info.size;
}

static inline char *svc_word(char **text)
{
    char *p = *text;
    while (*p == ' ' || *p == '\t')
        ++p;
    if (!*p || *p == '#')
        return NULL;
    char *start = p;
    while (*p && *p != ' ' && *p != '\t')
        ++p;
    if (*p)
        *p++ = '\0';
    *text = p;
    return start;
}

static inline bool svc_parse_definition(struct svc_definition *definition, unsigned length)
{
    if (length >= sizeof(definition->text))
        return false;
    char *text = definition->text;
    for (unsigned i = 0; i < length; ++i) {
        unsigned char ch = text[i];
        if (ch == '\r' && (i + 1 == length || text[i + 1] == '\n'))
            continue;
        if (ch != '\t' && ch != '\n' && (ch < ' ' || ch >= 127))
            return false;
    }
    text[length] = '\0';
    definition->argc = 0;
    definition->restart_on_failure = false;
    definition->health_port = NULL;
    definition->health_path = NULL;
    definition->health_expected = NULL;
    bool restart_seen = false;
    while (*text) {
        char *line = text;
        while (*text && *text != '\n')
            ++text;
        if (text > line && text[-1] == '\r')
            text[-1] = '\0';
        if (*text)
            *text++ = '\0';

        const char *directive = svc_word(&line);
        if (!directive)
            continue;
        if (!strcmp(directive, "exec") && !definition->argc) {
            const char *argument = svc_word(&line);
            if (!argument || !solin_pkg_path_valid(argument, true))
                return false;
            do {
                if (definition->argc == SOLIN_ARG_MAX)
                    return false;
                definition->argv[definition->argc++] = argument;
            } while ((argument = svc_word(&line)) != NULL);
        } else if (!strcmp(directive, "restart") && !restart_seen) {
            const char *policy = svc_word(&line);
            if (!policy || svc_word(&line))
                return false;
            definition->restart_on_failure = !strcmp(policy, "on-failure");
            if (!definition->restart_on_failure && strcmp(policy, "never"))
                return false;
            restart_seen = true;
        } else if (!strcmp(directive, "health") && !definition->health_port) {
            const char *port = svc_word(&line);
            const char *path = svc_word(&line);
            uint16_t number;
            if (!port || strlen(port) > 5 || !socket_parse_port(port, &number) || !path || path[0] != '/' ||
                strlen(path) >= SOLIN_PATH_MAX)
                return false;
            for (const char *p = path; *p; ++p)
                if (*p == '#')
                    return false;
            definition->health_port = port;
            definition->health_path = path;
            /* svc_word consumed the separator. Keep the remaining body literal. */
            definition->health_expected = line;
        } else {
            return false;
        }
    }
    return definition->argc != 0;
}

static inline long svc_read_definition(const char *name, struct svc_definition *definition)
{
    if (!svc_name_valid(name))
        return SOLIN_FILE_INVALID;
    char path[SOLIN_PATH_MAX];
    svc_definition_path(path, name);
    struct solin_file_info info;
    long result = file_stat(path, &info, SOLIN_FILE_SELF);
    if (result != 1)
        return result < 0 ? result : SOLIN_FILE_MISSING;
    if (info.kind != SOLIN_FILE_DATA || info.size >= sizeof(definition->text))
        return SOLIN_FILE_INVALID;
    long length = file_read(path, definition->text, sizeof(definition->text));
    if (length < 0)
        return length;
    return svc_parse_definition(definition, length) ? 0 : SOLIN_FILE_INVALID;
}

#endif
