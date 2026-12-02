/* Small external commands share one binary and dispatch on argv[0]. */
#include "api.h"
#include "stream.h"
#include <stddef.h>

static int equal(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static int number(unsigned long value)
{
    char digits[24];
    char *end = digits + sizeof(digits);
    char *start = format_unsigned(end, value);
    return write_all(1, start, end - start);
}

static int show_processes(void)
{
    static const char *const states[] = {"running", "runnable", "waiting", "exited"};
    if (!write_string(1, "PID  STATE       COMMAND\n"))
        return 1;
    struct solin_process_info info;
    long result;
    for (unsigned i = 0; (result = process_info(i, &info)) > 0; ++i) {
        if (info.state >= sizeof(states) / sizeof(states[0]) ||
            !number(info.pid) || !write_string(1, "    ") ||
            !write_string(1, states[info.state]) || !write_string(1, "    ") ||
            !write_string(1, info.name) || !write_string(1, "\n"))
            return 1;
    }
    return result < 0;
}

static int show_memory(void)
{
    struct solin_memory_info info;
    return system_memory(&info) < 0 ||
        !write_string(1, "RAM (KiB)  total ") || !number(info.total_kib) ||
        !write_string(1, "  reserved ") || !number(info.reserved_kib) ||
        !write_string(1, "  free ") || !number(info.free_kib) || !write_string(1, "\n");
}

static int change_file(const char *cmd, int argc, char **argv)
{
    int writing = equal(cmd, "write");
    if (argc < 2 || (!writing && argc > 2)) {
        write_string(2, argc < 2 ? "A path is required.\n" : "Expected a single path.\n");
        return 1;
    }
    long result;
    if (writing) {
        /* Publish the entire command as one filesystem update. */
        size_t bytes = 0;
        for (int i = 2; i < argc; ++i) {
            if (i > 2)
                ++bytes;
            for (const char *p = argv[i]; *p; ++p)
                ++bytes;
        }
        char *data = user_alloc(bytes + 1);
        if (!data) {
            write_string(2, "Out of memory.\n");
            return 1;
        }
        size_t used = 0;
        for (int i = 2; i < argc; ++i) {
            if (i > 2)
                data[used++] = ' ';
            for (const char *p = argv[i]; *p; ++p)
                data[used++] = *p;
        }
        result = file_write(argv[1], data, used, 0);
    } else if (equal(cmd, "mkdir")) {
        result = file_mkdir(argv[1]);
    } else if (equal(cmd, "touch")) {
        result = file_touch(argv[1]);
    } else {
        result = file_remove(argv[1]);
    }
    if (result == SOLIN_FILE_ROOT)
        write_string(2, equal(cmd, "rm") ? "Cannot remove the root directory.\n" :
                                          "The root directory has no timestamp.\n");
    else if (result < 0)
        print_file_error(result);
    return result < 0;
}

int main(int argc, char **argv)
{
    if (argc == 0)
        return 1;
    const char *cmd = argv[0];
    for (const char *p = cmd; *p; ++p)
        if (*p == '/')
            cmd = p + 1;
    if (equal(cmd, "echo")) {
        for (int i = 1; i < argc; ++i)
            if ((i > 1 && !write_string(1, " ")) || !write_string(1, argv[i]))
                return 1;
        return !write_string(1, "\n");
    }
    if (equal(cmd, "mv")) {
        if (argc != 3) {
            write_string(2, "Usage: mv SOURCE DESTINATION\n");
            return 1;
        }
        long result = file_rename(argv[1], argv[2]);
        if (result == SOLIN_FILE_ROOT)
            write_string(2, "Cannot rename or replace the root directory.\n");
        else if (result == SOLIN_FILE_DIRECTORY_ALIAS)
            write_string(2, "Use directory names when renaming.\n");
        else if (result < 0)
            print_file_error(result);
        return result < 0;
    }
    if (equal(cmd, "fsck")) {
        if (argc != 1) {
            write_string(2, "Usage: fsck\n");
            return 1;
        }
        long blocks = file_check();
        if (blocks < 0) {
            write_string(2, "Filesystem check failed.\n");
            return 1;
        }
        return !write_string(1, "Filesystem is consistent. ") || !number(blocks) ||
            !write_string(1, " allocated blocks.\n");
    }
    if (equal(cmd, "ps"))
        return show_processes();
    if (equal(cmd, "free"))
        return show_memory();
    if (equal(cmd, "uname"))
        return !write_string(1, "Solin aarch64\n");
    if (equal(cmd, "uptime"))
        return !number(system_uptime()) || !write_string(1, " seconds\n");
    if (equal(cmd, "poweroff"))
        return system_poweroff() < 0;
    if (equal(cmd, "reboot"))
        return system_reboot() < 0;
    if (equal(cmd, "release-install")) {
        if (argc != 3) {
            write_string(2, "Usage: release-install KERNEL.elf BIN-DIRECTORY\n");
            return 1;
        }
        long result = release_install(argv[1], argv[2]);
        if (result == SOLIN_FILE_BUSY)
            write_string(2, "Boot the existing trial before staging a release. Use an ordinary build directory.\n");
        else if (result == SOLIN_FILE_MISSING)
            write_string(2, "A release input is missing. Build the kernel and userland first.\n");
        else if (result < 0)
            print_file_error(result);
        else
            write_string(1, "Release staged for trial on the next boot.\n");
        return result < 0;
    }
    if (equal(cmd, "kernel-install")) {
        if (argc != 2) {
            write_string(2, "Usage: kernel-install KERNEL.elf\n");
            return 1;
        }
        long result = kernel_install(argv[1]);
        if (result == SOLIN_FILE_BUSY)
            write_string(2, "Boot the existing kernel trial before installing another.\n");
        else if (result == SOLIN_FILE_BAD_EXECUTABLE)
            write_string(2, "Invalid Solin ARM64 kernel ELF or kernel exceeds 2 MiB.\n");
        else if (result < 0)
            print_file_error(result);
        else
            write_string(1, "Kernel staged for trial on the next boot.\n");
        return result < 0;
    }
    if (equal(cmd, "mkdir") || equal(cmd, "touch") || equal(cmd, "write") || equal(cmd, "rm"))
        return change_file(cmd, argc, argv);
    return 1;
}
