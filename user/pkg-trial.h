#ifndef SOLIN_PKG_TRIAL_H
#define SOLIN_PKG_TRIAL_H

#include "pkg-local.h"
#include "service_runtime.h"

struct pkg_trial {
    const char *service, *url, *expected;
    char executable[SOLIN_PATH_MAX];
};

static bool pkg_trial_resume(const char *service)
{
    if (service_call(SVC_START, service, NULL) < 0) {
        pkg_format_error("pkg: Could not restart the previous service.\n");
        return false;
    }
    service_call(SVC_RELEASE, service, NULL);
    return true;
}

/* The supervisor holds an exclusive service lease through the health check.
   If this client exits, the supervisor can still stop the trial and restore it. */
static int pkg_trial_activate(struct pkg_trial *trial, const struct solin_pkg_install *plans,
                              unsigned count)
{
    struct solin_process_info process;
    if (process_info(SOLIN_PROCESS_MAX - 1, &process) != 0)
        return pkg_format_error("pkg: A free process slot is required for the health check.\n");
    struct solin_service_result service;
    if (service_call(SVC_QUIESCE, trial->service, &service) < 0)
        return pkg_format_error("pkg: Could not pause the supervised service.\n");
    if (!service.active) {
        service_call(SVC_RELEASE, trial->service, NULL);
        return pkg_format_error("pkg: Start the supervised service before upgrading it.\n");
    }

    struct solin_pkg_info blocked = {0};
    long result = package_trial_install(plans, count, &blocked, service.path);
    if (result == 0) {
        memcpy(trial->executable, service.path, strlen(service.path) + 1);
        return 0;
    }
    pkg_trial_resume(trial->service);
    if (result == SOLIN_FILE_DEPENDENCY) {
        write_string(2, "pkg: Candidate dependency check failed for ");
        write_string(2, blocked.name);
        return pkg_format_error(".\n");
    }
    if (result == SOLIN_FILE_INVALID)
        return pkg_format_error("pkg: The installed package and candidate must own the service executable.\n");
    if (result == SOLIN_FILE_BUSY)
        return pkg_format_error("pkg: A trial is pending or another process is using a candidate package.\n");
    return pkg_local_error(result);
}

static bool pkg_trial_probe(const struct pkg_trial *trial, unsigned long service_pid)
{
    char pid_text[22];
    char *end = &pid_text[sizeof(pid_text) - 1];
    *end = '\0';
    const char *argv[] = {"health", trial->url, trial->expected, format_unsigned(end, service_pid)};
    const struct solin_spawn_options options = {0, 1, 2, SOLIN_SPAWN_SAME_GROUP, 0};
    long pid = process_spawn("/bin/health", sizeof(argv) / sizeof(argv[0]), argv, &options);
    int status;
    return pid > 0 && process_wait(pid, &status, 0) == pid && status == 0;
}

static unsigned long pkg_trial_pid(const struct pkg_trial *trial, unsigned operation)
{
    struct solin_service_result service;
    if (service_call(operation, trial->service, &service) < 0 ||
        strcmp(service.path, trial->executable))
        return 0;
    return service.pid;
}

static int pkg_trial_check(const struct pkg_trial *trial)
{
    if (pkg_trial_pid(trial, SVC_START)) {
        write_string(1, "pkg: Trial started for ");
        write_string(1, trial->service);
        write_string(1, ".\n");
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            unsigned long pid = pkg_trial_pid(trial, SVC_STATUS);
            if (pid && pkg_trial_probe(trial, pid) && pid == pkg_trial_pid(trial, SVC_STATUS)) {
                if (package_trial_finish(1) == 0) {
                    service_call(SVC_RELEASE, trial->service, NULL);
                    write_string(1, "pkg: Service trial confirmed.\n");
                    return 0;
                }
                break;
            }
        }
    }
    if (service_call(SVC_QUIESCE, trial->service, NULL) < 0)
        return pkg_format_error("pkg: Could not stop the candidate for rollback.\n");
    if (package_trial_finish(0) < 0)
        return pkg_format_error("pkg: Could not restore the previous packages. Reboot to retry recovery.\n");
    if (pkg_trial_resume(trial->service))
        return pkg_format_error("pkg: Service trial rolled back.\n");
    return pkg_format_error("pkg: Previous packages restored. The supervisor will retry the service.\n");
}

#endif
