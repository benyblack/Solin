#include "service.h"
#include "service_runtime.h"

enum service_state { STOPPED, RUNNING, BACKOFF, FAILED };
enum { MAX_RETRIES = 3, FIRST_RETRY_MS = 500, STABLE_RUN_MS = 10000 };

struct service {
    char name[SOLIN_SERVICE_NAME_SIZE];
    char path[SOLIN_SERVICE_PATH_SIZE];
    unsigned long pid, started, retry_at;
    unsigned failures;
    enum service_state state;
    bool restart_on_failure;
};

static struct service services[SOLIN_SERVICE_MAX];
static struct {
    struct service *service;
    unsigned long owner;
    bool was_active;
} lease;

static long control(unsigned action, unsigned long a0, unsigned long a1, unsigned long a2)
{
    return solin_service_control(action, a0, a1, a2);
}

static void append(struct solin_service_result *result, const char *text)
{
    unsigned length = strlen(text);
    unsigned room = sizeof(result->text) - result->length;
    if (length > room)
        length = room;
    memcpy(result->text + result->length, text, length);
    result->length += length;
}

static const char *decimal(long value, char text[24])
{
    unsigned long magnitude = value < 0 ? 0ul - (unsigned long)value : (unsigned long)value;
    char *end = text + 23;
    *end = 0;
    do {
        *--end = '0' + magnitude % 10;
        magnitude /= 10;
    } while (magnitude);
    if (value < 0)
        *--end = '-';
    return end;
}

static void log_line(struct service *service, const char *description, const char *detail, long value)
{
    long fd = control(SOLIN_SERVICE_LOG_OPEN, service - services, 0, 0);
    if (fd < 0)
        return;
    char line[128] = "svcd: ";
    unsigned length = sizeof("svcd: ") - 1;
    unsigned description_length = strlen(description);
    memcpy(line + length, description, description_length);
    length += description_length;
    char number[24];
    if (detail) {
        unsigned detail_length = strlen(detail);
        memcpy(line + length, detail, detail_length);
        length += detail_length;
        const char *text = decimal(value, number);
        unsigned number_length = strlen(text);
        memcpy(line + length, text, number_length);
        length += number_length;
    }
    line[length++] = '\n';
    fd_write(fd, line, length);
    fd_close(fd);
}

static struct service *find_service(const char *name)
{
    for (unsigned i = 0; i < SOLIN_SERVICE_MAX; ++i)
        if (!strcmp(services[i].name, name))
            return &services[i];
    return NULL;
}

static struct service *add_service(const char *name)
{
    for (unsigned i = 0; i < SOLIN_SERVICE_MAX; ++i) {
        struct service *service = &services[i];
        if (!*service->name) {
            memcpy(service->name, name, strlen(name) + 1);
            return service;
        }
    }
    /* Definitions may be uninstalled. Reclaim their inactive runtime entries. */
    for (unsigned i = 0; i < SOLIN_SERVICE_MAX; ++i) {
        struct service *service = &services[i];
        if (service != lease.service && (service->state == STOPPED || service->state == FAILED)) {
            char path[SOLIN_PATH_MAX];
            struct solin_file_info info;
            svc_definition_path(path, service->name);
            long present = file_stat(path, &info, SOLIN_FILE_SELF);
            if (!present || present == SOLIN_FILE_MISSING || present == SOLIN_FILE_PARENT_MISSING) {
                *service = (struct service){0};
                memcpy(service->name, name, strlen(name) + 1);
                control(SOLIN_SERVICE_LOG_CLEAR, i, 0, 0);
                return service;
            }
        }
    }
    return NULL;
}

static bool active(const struct service *service)
{
    return service && (service->state == RUNNING || service->state == BACKOFF);
}

static void failed(struct service *service)
{
    service->state = FAILED;
    if (!service->restart_on_failure)
        return;
    if (service->failures >= MAX_RETRIES) {
        log_line(service, "retry limit reached; retries stopped", " limit=", MAX_RETRIES);
        return;
    }
    unsigned delay = FIRST_RETRY_MS << service->failures;
    ++service->failures;
    service->retry_at = system_uptime_ms() + delay;
    service->state = BACKOFF;
    log_line(service, "retry scheduled", " delay_ms=", delay);
}

static long launch(struct service *service, const struct svc_definition *definition)
{
    service->restart_on_failure = definition->restart_on_failure;
    memcpy(service->path, definition->argv[0], strlen(definition->argv[0]) + 1);
    long fd = control(SOLIN_SERVICE_LOG_OPEN, service - services, 0, 0);
    long pid = fd;
    if (fd >= 0) {
        const struct solin_spawn_options options = {
            .input_fd = -1, .output_fd = fd, .error_fd = fd, .flags = SOLIN_SPAWN_SUPERVISED,
        };
        pid = process_spawn(service->path, definition->argc, definition->argv, &options);
        fd_close(fd);
    }
    if (pid < 0) {
        log_line(service, "could not start", " error=", pid);
        failed(service);
        return pid;
    }
    service->started = system_uptime_ms();
    service->pid = pid;
    service->state = RUNNING;
    log_line(service, "started", " pid=", pid);
    return 0;
}

static void stop(struct service *service)
{
    if (service->pid)
        control(SOLIN_SERVICE_STOP_TREE, service->pid, 0, 0);
    service->pid = 0;
    service->failures = 0;
    if (service->state != STOPPED)
        log_line(service, "stopped", NULL, 0);
    service->state = STOPPED;
}

static void reap_children(void)
{
    int status;
    long pid;
    while ((pid = process_wait(0, &status, SOLIN_WAIT_NOHANG)) > 0) {
        for (unsigned i = 0; i < SOLIN_SERVICE_MAX; ++i) {
            struct service *service = &services[i];
            if (service->pid != (unsigned long)pid)
                continue;
            control(SOLIN_SERVICE_STOP_TREE, pid, 0, 0);
            service->pid = 0;
            if (system_uptime_ms() - service->started >= STABLE_RUN_MS)
                service->failures = 0;
            log_line(service, "exited", " status=", status);
            if (status)
                failed(service);
            else
                service->state = STOPPED;
            break;
        }
    }
}

static long launch_configured(struct service *service)
{
    struct svc_definition definition;
    long result = svc_read_definition(service->name, &definition);
    if (result < 0) {
        log_line(service, "could not read service definition", " error=", result);
        failed(service);
        return result;
    }
    return launch(service, &definition);
}

static unsigned long restart_due_services(void)
{
    unsigned long deadline = 0;
    for (unsigned i = 0; i < SOLIN_SERVICE_MAX; ++i) {
        struct service *service = &services[i];
        if (service->state == BACKOFF && service->retry_at <= system_uptime_ms())
            launch_configured(service);
        if (service->state == BACKOFF && (!deadline || deadline > service->retry_at))
            deadline = service->retry_at;
    }
    return deadline;
}

static void start_enabled(void)
{
    char name[SOLIN_NAME_MAX];
    struct solin_file_info info;
    for (unsigned i = 0; file_stat(SVC_ENABLED_DIR, &info, i) == 1; ++i) {
        memcpy(name, info.name, sizeof(name));
        if (!svc_name_valid(name) || info.kind != SOLIN_FILE_DATA || info.size)
            continue;
        struct service *service = add_service(name);
        if (!service) {
            print("svcd: too many selected services; remaining services skipped.\n");
            break;
        }
        launch_configured(service);
    }
}

static void details(struct solin_service_result *result, const struct service *service,
                    const struct svc_definition *definition, long definition_status)
{
    if (service) {
        result->active = active(service);
        result->pid = service->pid;
    }
    const char *path = definition_status == 0 ? definition->argv[0] : NULL;
    if (service && *service->path && (active(service) || !path))
        path = service->path;
    if (path)
        memcpy(result->path, path, strlen(path) + 1);
}

static void status_line(struct solin_service_result *result, const char *name,
                        const struct service *service, long definition_status)
{
    static const char *const states[] = {" stopped", " running", " backoff", " failed"};
    append(result, name);
    if (service)
        append(result, states[service->state]);
    else
        append(result, definition_status < 0 ? " invalid" : " stopped");
    if (service && service->pid) {
        char number[24];
        append(result, " pid=");
        append(result, decimal(service->pid, number));
    }
    append(result, svc_enabled(name) ? " enabled" : " disabled");
    if (service && definition_status < 0)
        append(result, definition_status == SOLIN_FILE_INVALID ? " invalid definition" :
                      " definition unavailable");
    append(result, "\n");
}

static bool definition_missing(long status)
{
    return status == SOLIN_FILE_MISSING || status == SOLIN_FILE_PARENT_MISSING;
}

static void list_services(struct solin_service_result *result)
{
    char name[SOLIN_NAME_MAX];
    struct solin_file_info info;
    bool seen[SOLIN_SERVICE_MAX] = {0};
    for (unsigned i = 0; file_stat(SVC_DEFINITION_DIR, &info, i) == 1; ++i) {
        if (info.kind != SOLIN_FILE_DATA)
            continue;
        memcpy(name, info.name, sizeof(name));
        if (!svc_definition_name(name))
            continue;
        struct service *service = find_service(name);
        if (service)
            seen[service - services] = true;
        struct svc_definition definition;
        status_line(result, name, service, svc_read_definition(name, &definition));
        if (sizeof(result->text) - result->length < 120) {
            append(result, "More services available; query a service by name.\n");
            return;
        }
    }
    for (unsigned i = 0; i < SOLIN_SERVICE_MAX; ++i) {
        if (*services[i].name && !seen[i]) {
            status_line(result, services[i].name, &services[i], SOLIN_FILE_MISSING);
            if (sizeof(result->text) - result->length < 120) {
                append(result, "More services available; query a service by name.\n");
                return;
            }
        }
    }
    if (!result->length)
        append(result, "No services installed.\n");
}

static void error(struct solin_service_result *result, const char *name, long code, const char *text)
{
    append(result, "svc: ");
    append(result, name);
    append(result, " ");
    append(result, text);
    append(result, "\n");
    result->status = code;
}

static void request_service(unsigned long caller, struct solin_service_request *request,
                            struct solin_service_result *result)
{
    request->name[sizeof(request->name) - 1] = 0;
    const char *name = request->name;
    if (request->operation == SVC_LIST || (request->operation == SVC_STATUS && !*name)) {
        list_services(result);
        return;
    }
    if (!svc_name_valid(name)) {
        error(result, name, SOLIN_FILE_INVALID, "invalid service name.");
        return;
    }

    struct service *service = find_service(name);
    struct svc_definition definition;
    long parsed = svc_read_definition(name, &definition);
    bool restoring = request->operation == SVC_RESTORE_QUIESCE;
    bool backup = request->operation == SVC_BACKUP_QUIESCE;
    bool quiesce = restoring || backup || request->operation == SVC_QUIESCE;
    if (!service && definition_missing(parsed) && !restoring) {
        error(result, name, parsed, "service definition missing.");
        return;
    }
    if (request->operation == SVC_STATUS) {
        details(result, service, &definition, parsed);
        status_line(result, name, service, parsed);
        return;
    }
    if (request->operation == SVC_LOG) {
        if (service) {
            long length = control(SOLIN_SERVICE_LOG_READ, service - services,
                                  (unsigned long)result->text, 0);
            if (length >= 0)
                result->length = length;
        }
        if (!result->length) {
            append(result, name);
            append(result, " has no log entries.\n");
        }
        return;
    }

    if (lease.owner && (service == lease.service || quiesce) &&
        (caller != lease.owner || service != lease.service)) {
        error(result, name, SOLIN_FILE_BUSY, "has an active package trial.");
        return;
    }
    if (request->operation == SVC_RELEASE) {
        if (!service || service != lease.service || lease.owner != caller) {
            error(result, name, SOLIN_FILE_INVALID, "has no package trial for this caller.");
            return;
        }
        control(SOLIN_SERVICE_SET_LEASE, 0, 0, 0);
        lease.owner = 0;
        lease.service = NULL;
        return;
    }
    if (request->operation == SVC_STOP) {
        if (service)
            stop(service);
        status_line(result, name, service, parsed);
        return;
    }
    if (request->operation != SVC_START && request->operation != SVC_RESTART &&
        !quiesce) {
        error(result, name, SOLIN_FILE_INVALID, "unknown operation.");
        return;
    }
    if (parsed < 0 && !restoring && !(quiesce && lease.owner == caller) &&
        !(request->operation == SVC_START && service && service->state == RUNNING)) {
        error(result, name, parsed, "service definition unavailable or invalid.");
        return;
    }
    if (!service)
        service = add_service(name);
    if (!service) {
        error(result, name, SOLIN_FILE_FULL, "supervisor service table full.");
        return;
    }
    if (quiesce) {
        details(result, service, &definition, parsed);
        if (!lease.owner) {
            if (control(SOLIN_SERVICE_SET_LEASE, caller, (unsigned long)request->name, 0) < 0) {
                error(result, name, SOLIN_FILE_BUSY, "could not acquire the service lease.");
                return;
            }
            lease.owner = caller;
            lease.service = service;
            lease.was_active = result->active;
        }
        result->active = lease.was_active;
        stop(service);
        if (backup)
            control(SOLIN_SERVICE_FREEZE_DATA, 1, 0, 0);
        return;
    }
    if (service == lease.service && caller == lease.owner)
        control(SOLIN_SERVICE_FREEZE_DATA, 0, 0, 0);
    if (request->operation == SVC_RESTART || service->state != RUNNING) {
        stop(service);
        result->status = launch(service, &definition);
    }
    details(result, service, &definition, parsed);
    if (result->status < 0)
        append(result, "svc: could not start service. See svc log.\n");
    status_line(result, name, service, parsed);
}

static void recover_abandoned_trial(void)
{
    if (!lease.owner || control(SOLIN_SERVICE_OWNER_ALIVE, lease.owner, 0, 0) == 1)
        return;
    struct service *service = lease.service;
    if (control(SOLIN_SERVICE_LEASE_CONFIRMED, 0, 0, 0) == 1) {
        control(SOLIN_SERVICE_SET_LEASE, 0, 0, 0);
        lease.owner = 0;
        lease.service = NULL;
        return;
    }
    control(SOLIN_SERVICE_FREEZE_DATA, 0, 0, 0);
    stop(service);
    long result = package_trial_finish(false);
    if (result < 0 && result != SOLIN_FILE_MISSING) {
        log_line(service, "abandoned package trial rollback failed", " error=", result);
        service->state = FAILED;
    } else {
        log_line(service, "package trial owner exited; recovered service", NULL, 0);
        if (lease.was_active)
            launch_configured(service);
    }
    control(SOLIN_SERVICE_SET_LEASE, 0, 0, 0);
    lease.owner = 0;
    lease.service = NULL;
}

int main(void)
{
    if (control(SOLIN_SERVICE_REGISTER, 0, 0, 0) < 0)
        return 1;
    start_enabled();
    control(SOLIN_SERVICE_READY, 0, 0, 0);
    for (;;) {
        recover_abandoned_trial();
        reap_children();
        unsigned long deadline = restart_due_services();
        struct solin_service_request request;
        long caller = control(SOLIN_SERVICE_RECEIVE, (unsigned long)&request, deadline, lease.owner);
        if (caller < 0)
            return 1;
        if (caller > 0) {
            struct solin_service_result result = {0};
            request_service(caller, &request, &result);
            control(SOLIN_SERVICE_REPLY, caller, (unsigned long)&result, 0);
        }
    }
}
