#include "solin.h"
#include "store.h"
#include <stdbool.h>
#include <stddef.h>

static bool equals(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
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

static unsigned find_file(const char *name)
{
    const struct file *files = store_files();
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (equals(files[i].name, name))
            return i;
    return FILE_COUNT;
}

static void write_file(char *args)
{
    char *name = take_word(&args);
    size_t length = 0;
    while (name[length])
        ++length;
    if (!length || length >= NAME_SIZE) {
        console_print("Use a name of 1 to 31 characters.\n");
        return;
    }
    unsigned slot = find_file(name);
    if (slot == FILE_COUNT)
        slot = find_file("");
    if (slot == FILE_COUNT)
        console_print("Storage is full.\n");
    else if (!store_set(slot, name, args))
        console_print("Write failed. Check the disk.\n");
}

static void print_line(const char *s)
{
    console_print(s);
    console_putc('\n');
}

static void execute(char *line)
{
    char *args = line;
    const char *cmd = take_word(&args);
    if (!*cmd)
        return;
    if (equals(cmd, "help")) {
        print_line("help | run NAME | uname | uptime | echo TEXT | write NAME TEXT | ls | cat NAME | rm NAME | reboot | poweroff");
    } else if (equals(cmd, "run")) {
        char *name = take_word(&args);
        unsigned slot = find_file(name);
        if (!*name || *args)
            print_line("Usage: run NAME");
        else if (slot == FILE_COUNT)
            print_line("File not found.");
        else
            run_program(slot);
    } else if (equals(cmd, "uname")) {
        print_line("Solin aarch64");
    } else if (equals(cmd, "uptime")) {
        console_uint(uptime_seconds());
        print_line(" seconds");
    } else if (equals(cmd, "echo")) {
        print_line(args);
    } else if (equals(cmd, "write")) {
        write_file(args);
    } else if (equals(cmd, "ls")) {
        const struct file *files = store_files();
        for (size_t i = 0; i < FILE_COUNT; ++i)
            if (files[i].name[0])
                print_line(files[i].name);
    } else if (equals(cmd, "cat") || equals(cmd, "rm")) {
        unsigned slot = *args ? find_file(args) : FILE_COUNT;
        if (slot == FILE_COUNT)
            print_line("File not found.");
        else if (equals(cmd, "cat") && store_program_size(slot))
            print_line("Executable file.");
        else if (equals(cmd, "cat"))
            print_line(store_files()[slot].text);
        else if (!store_set(slot, "", ""))
            print_line("Removal failed. Check the disk.");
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
