#ifndef SOLIN_SERVICE_RUNTIME_H
#define SOLIN_SERVICE_RUNTIME_H

#include "api.h"

static inline long service_wait_ready(unsigned long pid)
{
    return solin_service_control(SOLIN_SERVICE_WAIT_READY, pid, 0, 0);
}

static inline long service_call(unsigned operation, const char *name,
                                struct solin_service_result *result)
{
    struct solin_service_request request = {.operation = operation};
    struct solin_service_result fallback;
    if (!result)
        result = &fallback;
    *result = (struct solin_service_result){0};
    if (name) {
        unsigned i = 0;
        while (name[i]) {
            if (i == sizeof(request.name) - 1)
                return SOLIN_FILE_NAME_TOO_LONG;
            request.name[i] = name[i];
            ++i;
        }
    }
    long status = solin_service_call(&request, result);
    return status < 0 ? status : result->status;
}

static inline long svc_request(unsigned operation, const char *name)
{
    struct solin_service_result result;
    long status = service_call(operation, name, &result);
    unsigned cursor = 0;
    while (cursor < result.length) {
        long count = fd_write(1, result.text + cursor, result.length - cursor);
        if (count <= 0)
            return count < 0 ? count : SOLIN_FILE_IO;
        cursor += count;
    }
    if (!result.length && status < 0)
        print(status == SOLIN_SERVICE_OFFLINE ? "svc: supervisor unavailable.\n" :
              status == SOLIN_SERVICE_TIMEOUT ? "svc: supervisor request timed out.\n" :
              "svc: invalid request.\n");
    return status;
}

#endif
