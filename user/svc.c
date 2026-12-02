#include "svc-backup.h"
#include "service.h"
#include "service_runtime.h"
#include "stream.h"

static int usage(void)
{
    write_string(2, "Usage: svc list | svc status [NAME]\n"
                    "       svc enable|disable|start|stop|restart|log NAME\n"
                    "       svc backup|restore NAME FILE | svc verify FILE\n");
    return 1;
}

static int report_error(const char *name, const char *operation, long error)
{
    write_string(2, "svc: ");
    write_string(2, name);
    write_string(2, " ");
    write_string(2, operation);
    write_string(2, ": ");
    if (error == SOLIN_FILE_INVALID && !strcmp(operation, "definition"))
        write_string(2, "Invalid service definition.\n");
    else
        print_file_error(error);
    return 1;
}

static long ensure_enabled_directory(void)
{
    long result = file_mkdir(SVC_ENABLED_DIR);
    if (result != SOLIN_FILE_EXISTS)
        return result;
    struct solin_file_info info;
    result = file_stat(SVC_ENABLED_DIR, &info, SOLIN_FILE_SELF);
    if (result != 1)
        return result < 0 ? result : SOLIN_FILE_MISSING;
    return info.kind == SOLIN_FILE_DIRECTORY ? 0 : SOLIN_FILE_NOT_DIRECTORY;
}

static bool absent(long result)
{
    return result == SOLIN_FILE_MISSING || result == SOLIN_FILE_PARENT_MISSING;
}

static int change_boot_selection(const char *name, bool enable)
{
    const char *operation = enable ? "enable" : "disable";
    if (enable) {
        struct svc_definition definition;
        long result = svc_read_definition(name, &definition);
        if (result < 0)
            return report_error(name, "definition", result);
        result = ensure_enabled_directory();
        if (result < 0)
            return report_error(name, operation, result);
    }

    char path[SOLIN_PATH_MAX];
    svc_enabled_path(path, name);
    struct solin_file_info info;
    long result = file_stat(path, &info, SOLIN_FILE_SELF);
    if (result == 1) {
        if (info.kind != SOLIN_FILE_DATA || info.size)
            return report_error(name, operation, SOLIN_FILE_EXISTS);
        if (!enable)
            result = file_remove(path);
    } else if (absent(result) && enable) {
        result = file_touch(path);
    }
    if (result < 0 && (enable || !absent(result)))
        return report_error(name, operation, result);

    write_string(1, name);
    write_string(1, enable ? " enabled for boot.\n" : " disabled for boot.\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "verify"))
        return svc_verify(argv[2]);
    if (argc == 4 && !strcmp(argv[1], "backup"))
        return svc_backup(argv[2], argv[3]);
    if (argc == 4 && !strcmp(argv[1], "restore")) {
        const char *args[] = {"pkg", "restore-service", argv[2], argv[3]};
        const struct solin_spawn_options options = {0, 1, 2, SOLIN_SPAWN_SAME_GROUP, 0};
        long pid = process_spawn("/bin/pkg", 4, args, &options);
        int status = 1;
        if (pid <= 0 || process_wait(pid, &status, 0) != pid) {
            write_string(2, "svc: Could not run the package manager for restore.\n");
            return 1;
        }
        return status;
    }
    if (argc == 2 && !strcmp(argv[1], "list"))
        return svc_request(SVC_LIST, NULL) < 0;
    if (argc == 2 && !strcmp(argv[1], "status"))
        return svc_request(SVC_STATUS, NULL) < 0;
    if (argc != 3)
        return usage();
    const char *name = argv[2];
    if (!svc_name_valid(name)) {
        write_string(2, "svc: Invalid service name.\n");
        return 1;
    }
    if (!strcmp(argv[1], "enable"))
        return change_boot_selection(name, true);
    if (!strcmp(argv[1], "disable"))
        return change_boot_selection(name, false);

    static const struct {
        const char *name;
        unsigned operation;
    } commands[] = {
        {"status", SVC_STATUS}, {"start", SVC_START}, {"stop", SVC_STOP},
        {"restart", SVC_RESTART}, {"log", SVC_LOG},
    };
    for (unsigned i = 0; i < sizeof(commands) / sizeof(*commands); ++i)
        if (!strcmp(argv[1], commands[i].name))
            return svc_request(commands[i].operation, name) < 0;
    return usage();
}
