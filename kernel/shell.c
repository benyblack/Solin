#include "solin.h"
#include "store.h"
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

static void list_entry(unsigned slot, bool details)
{
    if (details) {
        console_print(store_directory(slot) ? "dir  " : store_program_size(slot) ? "exec " : "file ");
        console_uint(store_modified(slot));
        console_putc(' ');
    }
    console_print(store_files()[slot].name);
    if (store_directory(slot))
        console_putc('/');
    console_putc('\n');
}

static void file_command(const char *cmd, char *args)
{
    bool list = equals(cmd, "ls"), write = equals(cmd, "write"), mkdir = equals(cmd, "mkdir");
    char *name = take_word(&args);
    bool details = list && equals(name, "-l");
    if (details)
        name = take_word(&args);
    if (!write && *args) {
        print_line("Expected a single path.");
        return;
    }
    struct path path = {.parent = ROOT_SLOT, .slot = ROOT_SLOT};
    const char *reason = NULL;
    if (!list || *name)
        reason = store_lookup(name, mkdir, &path);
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

    if (list) {
        if (directory) {
            for (unsigned i = 0; i < FILE_COUNT; ++i)
                if (store_files()[i].name[0] && store_parent(i) == slot)
                    list_entry(i, details);
        } else {
            list_entry(slot, details);
        }
    } else if (mkdir) {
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
    } else if (equals(cmd, "run")) {
        run_program(slot);
    } else if (store_program_size(slot)) {
        print_line("Executable file.");
    } else if (store_files()[slot].text[0]) {
        print_line(store_files()[slot].text);
    }
}

static void execute(char *line)
{
    char *args = line;
    const char *cmd = take_word(&args);
    if (!*cmd)
        return;
    if (equals(cmd, "help")) {
        print_line("ls [-l] [PATH] | cat PATH | echo TEXT | mkdir PATH | rm PATH | touch PATH");
        print_line("ps | uname | free | uptime | poweroff | reboot");
        print_line("write PATH TEXT | run PATH | help");
    } else if (equals(cmd, "ps")) {
        process_report();
    } else if (equals(cmd, "free")) {
        memory_report();
    } else if (equals(cmd, "uname")) {
        print_line("Solin aarch64");
    } else if (equals(cmd, "uptime")) {
        console_uint(uptime_seconds());
        print_line(" seconds");
    } else if (equals(cmd, "echo")) {
        print_line(args);
    } else if (equals(cmd, "ls") || equals(cmd, "cat") || equals(cmd, "mkdir") ||
               equals(cmd, "rm") || equals(cmd, "touch") || equals(cmd, "write") || equals(cmd, "run")) {
        file_command(cmd, args);
    } else if (equals(cmd, "reboot")) {
        reboot();
    } else if (equals(cmd, "poweroff")) {
        poweroff();
    } else {
        print_line("Unknown command. Type help.");
    }
}

void shell_run(void)
{
    char line[LINE_SIZE];
    size_t length = 0;
    bool overflow = false;
    bool after_cr = false;
    console_print("solin# ");
    for (;;) {
        char c = console_getc();
        if (after_cr && c == '\n') {
            after_cr = false;
            continue;
        }
        after_cr = c == '\r';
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
