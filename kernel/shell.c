#include "solin.h"
#include "store.h"
#include "user_abi.h"
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static bool equals(const char *a, const char *b)
{
    return strcmp(a, b) == 0;
}

static char *skip_spaces(char *s)
{
    while (*s == ' ' || *s == '\t')
        ++s;
    return s;
}

static char *take_word(char **rest)
{
    char *start = skip_spaces(*rest);
    char *end = start;
    while (*end && *end != ' ' && *end != '\t')
        ++end;
    if (*end)
        *end++ = 0;
    *rest = skip_spaces(end);
    return start;
}

static void print_line(const char *s)
{
    console_print(s);
    console_putc('\n');
}

static void file_command(const char *cmd, char *args)
{
    bool write = equals(cmd, "write"), mkdir = equals(cmd, "mkdir");
    char *name = take_word(&args);
    if (!write && *args) {
        print_line("Expected a single path.");
        return;
    }
    struct path path;
    const char *reason = store_lookup(name, mkdir, &path);
    if (reason) {
        print_line(reason);
        return;
    }
    unsigned slot = path.slot;
    bool directory = store_directory(slot);
    if (slot == NO_SLOT) {
        if (!mkdir && !write && !equals(cmd, "touch"))
            print_line("File not found.");
        else if (store_full())
            print_line("Storage is full.");
        else if (!store_put(&path, write ? args : "", mkdir, wall_seconds()))
            print_line("Write failed. Check the disk.");
        return;
    }

    if (mkdir) {
        print_line("File exists.");
    } else if (equals(cmd, "touch")) {
        if (slot == ROOT_SLOT)
            print_line("The root directory has no timestamp.");
        else if (!store_touch(slot, wall_seconds()))
            print_line("Write failed. Check the disk.");
    } else if (equals(cmd, "rm")) {
        if (slot == ROOT_SLOT)
            print_line("Cannot remove the root directory.");
        else if (directory && path.directory_alias)
            print_line("Use the directory's own name to remove it.");
        else if (directory && store_has_children(slot))
            print_line("Directory is not empty.");
        else if (!store_remove(slot))
            print_line("Removal failed. Check the disk.");
    } else if (directory) {
        print_line("Is a directory.");
    } else if (write) {
        if (!store_put(&path, args, false, wall_seconds()))
            print_line("Write failed. Check the disk.");
    }
}

static void kill_command(char *args)
{
    const char *arg = take_word(&args);
    uint64_t pid = 0;
    while (*arg >= '0' && *arg <= '9') {
        unsigned digit = *arg++ - '0';
        if (pid > (UINT64_MAX - digit) / 10) {
            print_line("Usage: kill PID");
            return;
        }
        pid = pid * 10 + digit;
    }
    if (*arg || *args || !pid)
        print_line("Usage: kill PID");
    else if (!process_kill(pid))
        print_line("No such user process.");
}

static bool take_background(char *text)
{
    char *end = text;
    while (*end)
        ++end;
    while (end > text && (end[-1] == ' ' || end[-1] == '\t'))
        --end;
    if (end == text || end[-1] != '&')
        return false;
    *--end = 0;
    return true;
}

static void launch_command(char *cmd, char *args, bool explicit_run)
{
    bool background = take_background(*args ? args : cmd);
    if (explicit_run)
        cmd = take_word(&args);
    if (!*cmd) {
        print_line("A path is required.");
        return;
    }

    const char *argv[SOLIN_ARG_MAX];
    unsigned argc = 0;
    argv[argc++] = cmd;
    args = skip_spaces(args);
    while (*args) {
        if (argc == SOLIN_ARG_MAX) {
            print_line("Too many arguments.");
            return;
        }
        argv[argc++] = take_word(&args);
    }

    const char *end = cmd;
    while (*end && *end != '/')
        ++end;
    bool search_bin = !explicit_run && !*end;
    char bin_path[SOLIN_NAME_MAX + sizeof("/bin/")];
    const char *path_name = cmd;
    if (search_bin) {
        size_t length = end - cmd;
        if (length >= SOLIN_NAME_MAX) {
            print_line("Unknown command. Type help.");
            return;
        }
        memcpy(bin_path, "/bin/", sizeof("/bin/") - 1);
        memcpy(bin_path + sizeof("/bin/") - 1, cmd, length + 1);
        path_name = bin_path;
    }

    struct path path;
    const char *reason = store_lookup(path_name, false, &path);
    if (reason || path.slot == NO_SLOT) {
        if (search_bin)
            print_line("Unknown command. Type help.");
        else
            print_line(reason ? reason : "File not found.");
        return;
    }
    if (store_directory(path.slot)) {
        print_line("Is a directory.");
        return;
    }
    int status;
    if (run_program(path.slot, background, argc, argv, &status) &&
        explicit_run && !background && status > 0) {
        console_print("Program exited with status ");
        console_uint(status);
        console_putc('\n');
    }
}

static void execute(char *line)
{
    char *args = line;
    char *cmd = take_word(&args);
    if (!*cmd)
        return;
    if (equals(cmd, "help")) {
        print_line("ls [-l] [PATH] | cat PATH | echo TEXT | mkdir PATH | rm PATH | touch PATH");
        print_line("ps | kill PID | uname | free | uptime | poweroff | reboot");
        print_line("write PATH TEXT | run PATH [ARGS] [&] | COMMAND [ARGS] [&] | help");
    } else if (equals(cmd, "ps")) {
        process_report();
    } else if (equals(cmd, "kill")) {
        kill_command(args);
    } else if (equals(cmd, "free")) {
        memory_report();
    } else if (equals(cmd, "uname")) {
        print_line("Solin aarch64");
    } else if (equals(cmd, "uptime")) {
        console_uint(uptime_seconds());
        print_line(" seconds");
    } else if (equals(cmd, "echo")) {
        print_line(args);
    } else if (equals(cmd, "mkdir") || equals(cmd, "rm") || equals(cmd, "touch") || equals(cmd, "write")) {
        file_command(cmd, args);
    } else if (equals(cmd, "reboot")) {
        reboot();
    } else if (equals(cmd, "poweroff")) {
        poweroff();
    } else {
        launch_command(cmd, args, equals(cmd, "run"));
    }
}

void shell_run(void)
{
    char line[LINE_SIZE];
    size_t length = 0;
    bool overflow = false;
    console_print("solin# ");
    for (;;) {
        char c = console_getc();
        if (c == '\r' || c == '\n' || c == 3) {
            console_putc('\n');
            line[length] = 0;
            if (c != 3) {
                if (overflow)
                    print_line("Line too long.");
                else
                    execute(line);
            }
            length = 0;
            overflow = false;
            console_print("solin# ");
        } else if (c == '\b' || c == 127) {
            if (length && !overflow) {
                --length;
                console_print("\b \b");
            }
        } else if (!overflow && (c == '\t' || (c >= ' ' && c <= '~'))) {
            if (length == sizeof(line) - 1) {
                overflow = true;
                console_putc('\a');
            } else {
                line[length++] = c;
                console_putc(c);
            }
        }
    }
}
