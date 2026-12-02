#include "stream.h"
#include <stdint.h>

enum { LINE_CAPACITY = 2048, PIPE_STAGES = 8, SCRIPT_BUFFER = 1024 };

enum token_type {
    END, WORD, PIPE, INPUT, OUTPUT, APPEND, BACKGROUND, SEPARATOR, INVALID
};

struct token {
    enum token_type type;
    const char *text;
};

struct lexer {
    const char *cursor;
    unsigned used;
    char words[LINE_CAPACITY];
};

enum builtin { EXTERNAL, CD, PWD, HELP, KILL, EXIT };

struct command {
    unsigned argc;
    const char *argv[SOLIN_ARG_MAX + 1];
    const char *input, *output;
    bool append;
    enum builtin builtin;
    bool explicit_run, search_bin;
    const char *path;
    char bin_path[SOLIN_COMPONENT_MAX + sizeof("/bin/")];
};

struct pipeline {
    struct command stages[PIPE_STAGES];
    unsigned count;
    bool background;
};

struct shell {
    bool interactive, exiting;
    int status, stdin_fd;
};

static bool equals(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool space(char c)
{
    return c == ' ' || c == '\t';
}

static const char *skip_spaces(const char *text)
{
    while (space(*text))
        ++text;
    return text;
}

static enum token_type operator_type(char c)
{
    switch (c) {
    case '|': return PIPE;
    case '<': return INPUT;
    case '>': return OUTPUT;
    case '&': return BACKGROUND;
    case ';': return SEPARATOR;
    default: return WORD;
    }
}

static struct token next_token(struct lexer *lexer)
{
    const char *cursor = skip_spaces(lexer->cursor);
    if (!*cursor || *cursor == '#') {
        lexer->cursor = cursor;
        return (struct token){END, 0};
    }

    enum token_type type = operator_type(*cursor);
    if (type != WORD) {
        ++cursor;
        if (type == OUTPUT && *cursor == '>') {
            ++cursor;
            type = APPEND;
        }
        lexer->cursor = cursor;
        return (struct token){type, 0};
    }

    unsigned start = lexer->used;
    while (*cursor && !space(*cursor) && operator_type(*cursor) == WORD) {
        char c = *cursor++;
        if (c == '\'' || c == '"') {
            char quote = c;
            while (*cursor && *cursor != quote) {
                if (quote == '"' && *cursor == '\\' && (cursor[1] == '"' || cursor[1] == '\\'))
                    ++cursor;
                if (lexer->used == sizeof(lexer->words))
                    return (struct token){INVALID, 0};
                lexer->words[lexer->used++] = *cursor++;
            }
            if (!*cursor)
                return (struct token){INVALID, 0};
            ++cursor;
        } else {
            if (c == '\\') {
                if (!*cursor)
                    return (struct token){INVALID, 0};
                c = *cursor++;
            }
            if (lexer->used == sizeof(lexer->words))
                return (struct token){INVALID, 0};
            lexer->words[lexer->used++] = c;
        }
    }

    if (lexer->used == sizeof(lexer->words))
        return (struct token){INVALID, 0};
    lexer->words[lexer->used++] = 0;
    lexer->cursor = cursor;
    return (struct token){WORD, &lexer->words[start]};
}

static void init_command(struct command *command)
{
    command->argc = 0;
    command->input = 0;
    command->output = 0;
    command->append = false;
    command->builtin = EXTERNAL;
    command->explicit_run = false;
    command->search_bin = false;
}

static bool parse_pipeline(struct lexer *lexer, struct pipeline *pipeline)
{
    pipeline->count = 1;
    pipeline->background = false;
    struct command *stage = &pipeline->stages[0];
    init_command(stage);

    for (;;) {
        struct token token = next_token(lexer);
        switch (token.type) {
        case WORD:
            if (stage->argc == SOLIN_ARG_MAX) {
                write_string(2, "Too many arguments.\n");
                return false;
            }
            stage->argv[stage->argc++] = token.text;
            stage->argv[stage->argc] = 0;
            break;
        case INPUT:
        case OUTPUT:
        case APPEND: {
            bool reading = token.type == INPUT;
            const char **path = reading ? &stage->input : &stage->output;
            if (*path) {
                write_string(2, "sh: duplicate redirection.\n");
                return false;
            }
            *path = next_token(lexer).text;
            if (!*path)
                goto invalid;
            if (!reading)
                stage->append = token.type == APPEND;
            break;
        }
        case PIPE:
            if (!stage->argc)
                goto invalid;
            if (pipeline->count == PIPE_STAGES) {
                write_string(2, "sh: too many pipeline stages.\n");
                return false;
            }
            stage = &pipeline->stages[pipeline->count++];
            init_command(stage);
            break;
        case END:
            if (pipeline->count == 1 && !stage->argc && !stage->input && !stage->output) {
                pipeline->count = 0;
                return true;
            }
            if (!stage->argc)
                goto invalid;
            return true;
        case BACKGROUND:
        case SEPARATOR:
            if (!stage->argc)
                goto invalid;
            pipeline->background = token.type == BACKGROUND;
            return true;
        case INVALID:
            goto invalid;
        }
    }

invalid:
    write_string(2, "sh: syntax error.\n");
    return false;
}

static enum builtin builtin_type(const char *name)
{
    if (equals(name, "cd"))
        return CD;
    if (equals(name, "pwd"))
        return PWD;
    if (equals(name, "help"))
        return HELP;
    if (equals(name, "kill"))
        return KILL;
    if (equals(name, "exit"))
        return EXIT;
    return EXTERNAL;
}

static bool has_slash(const char *text)
{
    while (*text && *text != '/')
        ++text;
    return *text == '/';
}

static void command_error(const struct command *command, long error)
{
    switch (error) {
    case SOLIN_FILE_MISSING:
    case SOLIN_FILE_PARENT_MISSING:
        if (command->search_bin) {
            write_string(2, "Unknown command. Type help.\n");
            return;
        }
        break;
    case SOLIN_PROCESS_NOT_EXECUTABLE:
    case SOLIN_PROCESS_EXEC_DENIED:
        write_string(2, "This file is not executable.\n");
        return;
    case SOLIN_PROCESS_INTERPRETER_LOOP:
        write_string(2, "Too many script interpreters.\n");
        return;
    case SOLIN_PROCESS_FULL:
        write_string(2, "Process table is full.\n");
        return;
    case SOLIN_PROCESS_ARGUMENTS:
        write_string(2, "Program arguments are too large.\n");
        return;
    case SOLIN_PROCESS_GROUP:
        write_string(2, "sh: cannot start process group.\n");
        return;
    case SOLIN_PROCESS_DESCRIPTORS:
        write_string(2, "sh: cannot inherit descriptors.\n");
        return;
    }
    print_file_error(error);
}

static bool resolve(struct command *command)
{
    command->explicit_run = equals(command->argv[0], "run");
    const char *name = command->argv[command->explicit_run];
    if (!name || !*name) {
        write_string(2, "A path is required.\n");
        return false;
    }

    command->search_bin = !command->explicit_run && !has_slash(name);
    command->path = name;
    if (command->search_bin) {
        const char prefix[] = "/bin/";
        unsigned i = 0;
        for (; prefix[i]; ++i)
            command->bin_path[i] = prefix[i];
        unsigned name_size = 0;
        while (name_size < SOLIN_COMPONENT_MAX && name[name_size])
            ++name_size;
        if (name_size == SOLIN_COMPONENT_MAX) {
            command_error(command, SOLIN_FILE_MISSING);
            return false;
        }
        for (unsigned j = 0; j <= name_size; ++j)
            command->bin_path[i + j] = name[j];
        command->path = command->bin_path;
    }

    struct solin_file_info_long info;
    long result = file_stat_long(command->path, &info, SOLIN_FILE_SELF);
    if (result <= 0) {
        command_error(command, result < 0 ? result : SOLIN_FILE_MISSING);
        return false;
    }
    if (info.kind != SOLIN_FILE_EXECUTABLE) {
        command_error(command, info.kind == SOLIN_FILE_DIRECTORY ? SOLIN_FILE_IS_DIRECTORY
                                                                : SOLIN_PROCESS_NOT_EXECUTABLE);
        return false;
    }
    return true;
}

static bool number(const char *text, unsigned long *value)
{
    if (!*text)
        return false;
    *value = 0;
    while (*text >= '0' && *text <= '9') {
        unsigned digit = *text++ - '0';
        if (*value > (UINT64_MAX - digit) / 10)
            return false;
        *value = *value * 10 + digit;
    }
    return !*text;
}

static int execute_builtin(struct shell *shell, enum builtin command, unsigned argc,
                           const char *const argv[], int output)
{
    unsigned long value;
    switch (command) {
    case CD: {
        if (argc > 2) {
            write_string(2, "Usage: cd [PATH]\n");
            return 1;
        }
        long result = chdir(argc == 1 ? "/" : argv[1]);
        if (result < 0)
            print_file_error(result);
        return result < 0;
    }
    case PWD: {
        if (argc != 1) {
            write_string(2, "Usage: pwd\n");
            return 1;
        }
        /* Repeated relative cd commands can build a cwd longer than one path argument. */
        static char path[SOLIN_CWD_MAX];
        long length = getcwd(path, sizeof(path));
        if (length < 0) {
            print_file_error(length);
            return 1;
        }
        path[length++] = '\n';
        return !write_all(output, path, length);
    }
    case HELP:
        return !write_string(output,
            "ls [-l] [PATH] | cat [PATH] | echo TEXT | mkdir PATH | rm PATH | touch PATH\n"
            "mv SOURCE DESTINATION | fsck | cc SOURCE OUTPUT | cc -c SOURCE OBJECT | ld OUTPUT OBJECT ...\n"
            "as SOURCE.S -o OBJECT | build-kernel [OUTPUT] | kernel-install KERNEL.elf\n"
            "cc --user SOURCE.c -o PROGRAM | build-userland | release-install KERNEL.elf BIN-DIRECTORY\n"
            "netstat | ether send|receive [COUNT] | ifconfig [ADDRESS NETMASK [GATEWAY]] | ping HOST [TIMEOUT_MS]\n"
            "udp-echo [PORT] | udp-send ADDRESS PORT MESSAGE | udp-send ADDRESS PORT -f FILE\n"
            "tcp-echo [PORT] | tcp-send ADDRESS PORT MESSAGE | httpd PORT DIRECTORY | fetch URL OUTPUT\n"
            "netup | dhcp | lookup HOST\n"
            "pkg trust URL PUBLIC_KEY | pkg update | pkg-sign public SEEDFILE | pkg-sign SEEDFILE GENERATION INDEX OUTPUT\n"
            "svc enable|disable|start|stop|restart|status|log NAME | svc list\n"
            "svc backup|restore NAME FILE | svc verify FILE\n"
            "pkg trial SERVICE PACKAGE URL EXPECTED | health URL EXPECTED\n"
            "pkg build NAME VERSION ELF OUTPUT | pkg build MANIFEST OUTPUT | pkg inspect FILE | pkg install FILE|NAME | pkg list | pkg remove NAME\n"
            "ps | kill PID | uname | free | uptime | poweroff | reboot\n"
            "cd [PATH] | pwd | exit [STATUS] | sh [SCRIPT] | grep PATTERN [FILE] | wc [-lwc] [FILE]\n"
            "write PATH TEXT | run PATH [ARGS] | COMMAND [ARGS] | help\n"
            "Use | for pipes, < for input, > or >> for output, and & for background jobs.\n");
    case KILL:
        if (argc != 2 || !number(argv[1], &value) || !value) {
            write_string(2, "Usage: kill PID\n");
            return 1;
        }
        if (process_kill(value) < 0) {
            write_string(2, "No such user process.\n");
            return 1;
        }
        return 0;
    case EXIT:
        value = shell->status;
        if (argc > 2 || (argc == 2 && (!number(argv[1], &value) || value > 255))) {
            write_string(2, "Usage: exit [STATUS]\n");
            return 1;
        }
        shell->exiting = true;
        return value;
    case EXTERNAL:
        return 1;
    }
    return 1;
}

static long open_redirect(const char *path, bool output, bool append)
{
    long fd = fd_open(path, output ? SOLIN_FD_WRONLY | SOLIN_FD_CREAT |
                                      (append ? SOLIN_FD_APPEND : SOLIN_FD_TRUNC)
                                  : SOLIN_FD_RDONLY);
    if (fd < 0)
        print_file_error(fd);
    return fd;
}

static void close_open(int fd)
{
    if (fd >= 0)
        fd_close(fd);
}

static int run_builtin(struct shell *shell, const struct command *command)
{
    int input = -1;
    int output = 1;
    if (command->input) {
        input = open_redirect(command->input, false, false);
        if (input < 0)
            return 1;
    }
    if (command->output) {
        output = open_redirect(command->output, true, command->append);
        if (output < 0) {
            close_open(input);
            return 1;
        }
    }

    int result = execute_builtin(shell, command->builtin, command->argc, command->argv, output);
    close_open(input);
    if (command->output)
        fd_close(output);
    return result;
}

static long spawn_stage(const struct shell *shell, const struct command *command,
                        bool background, unsigned long group, int *previous, bool more)
{
    int ends[2] = {-1, -1};
    int input = -1, output = -1;
    long pid = -1;
    if (more) {
        long result = fd_pipe(ends);
        if (result < 0) {
            print_file_error(result);
            goto done;
        }
    }
    if (command->input) {
        input = open_redirect(command->input, false, false);
        if (input < 0)
            goto done;
    }
    if (command->output) {
        output = open_redirect(command->output, true, command->append);
        if (output < 0)
            goto done;
    }

    struct solin_spawn_options options = {
        .input_fd = *previous >= 0 ? *previous : background ? -1 : shell->stdin_fd,
        .output_fd = more ? ends[1] : 1,
        .error_fd = 2,
        .group = group,
    };
    if (input >= 0)
        options.input_fd = input;
    if (output >= 0)
        options.output_fd = output;
    if (!background) {
        if (!shell->interactive) {
            options.flags = SOLIN_SPAWN_SAME_GROUP;
            options.group = 0;
        } else if (!more) {
            /* The terminal becomes the group's only when every stage exists. */
            options.flags = SOLIN_SPAWN_FOREGROUND;
        }
    }
    if (command->builtin != EXTERNAL) {
        const char *argv[] = {"sh", "-c", command->argv[0], 0};
        pid = process_spawn("/bin/sh", 3, argv, &options);
    } else {
        unsigned skip = command->explicit_run;
        pid = process_spawn(command->path, command->argc - skip, command->argv + skip, &options);
    }
    if (pid < 0)
        command_error(command, pid);

done:
    close_open(input);
    close_open(output);
    close_open(*previous);
    close_open(ends[1]);
    if (pid < 0)
        close_open(ends[0]);
    *previous = pid < 0 ? -1 : ends[0];
    return pid;
}

static void report_status(int status)
{
    char digits[20];
    char *end = digits + sizeof(digits);
    char *start = format_unsigned(end, status);
    write_string(1, "Program exited with status ");
    write_all(1, start, end - start);
    write_string(1, "\n");
}

static void report_background(unsigned long pid, const struct command *first)
{
    char digits[20];
    char *end = digits + sizeof(digits);
    char *start = format_unsigned(end, pid);
    write_string(1, "[");
    write_all(1, start, end - start);
    write_string(1, "] ");
    const char *name = first->argv[first->explicit_run];
    for (const char *cursor = name; *cursor; ++cursor)
        if (*cursor == '/')
            name = cursor + 1;
    write_string(1, name);
    write_string(1, "\n");
}

static void reap_background(void)
{
    int status;
    while (process_wait(0, &status, SOLIN_WAIT_NOHANG) > 0) {}
}

static int execute_pipeline(struct shell *shell, struct pipeline *pipeline)
{
    for (unsigned i = 0; i < pipeline->count; ++i) {
        struct command *command = &pipeline->stages[i];
        command->builtin = builtin_type(command->argv[0]);
        if (command->builtin != EXTERNAL) {
            if (pipeline->count == 1 && !pipeline->background)
                return run_builtin(shell, command);
            if ((command->builtin != PWD && command->builtin != HELP) || command->argc != 1) {
                write_string(2, "sh: this builtin requires a standalone foreground command.\n");
                return 1;
            }
        } else if (!resolve(command)) {
            return 1;
        }
    }

    unsigned long pids[PIPE_STAGES];
    unsigned launched = 0;
    int previous = -1;
    for (; launched < pipeline->count; ++launched) {
        long pid = spawn_stage(shell, &pipeline->stages[launched], pipeline->background,
                               launched ? pids[0] : 0, &previous, launched + 1 < pipeline->count);
        if (pid < 0)
            break;
        pids[launched] = pid;
    }

    bool failed = launched < pipeline->count;
    if (!failed && pipeline->background) {
        if (shell->interactive)
            report_background(pids[0], &pipeline->stages[0]);
        return 0;
    }
    if (failed)
        for (unsigned i = 0; i < launched; ++i)
            process_kill(pids[i]);

    int status = failed ? 1 : 0;
    for (unsigned i = 0; i < launched; ++i) {
        int child_status = 1;
        process_wait(pids[i], &child_status, 0);
        if (!failed)
            status = child_status;
    }
    if (shell->interactive && !pipeline->background)
        process_foreground(0);
    if (!failed && pipeline->count == 1 && pipeline->stages[0].explicit_run &&
        status > 0 && status != SOLIN_PROCESS_INTERRUPTED)
        report_status(status);
    return status < 0 ? 1 : status;
}

/* The original shell's bare write command takes the remainder verbatim. */
static bool verbatim_write(struct shell *shell, struct lexer *lexer)
{
    const char *text = skip_spaces(lexer->cursor);
    const char command[] = "write";
    unsigned i = 0;
    while (command[i] && text[i] == command[i])
        ++i;
    if (command[i] || !space(text[i]))
        return false;

    lexer->cursor = text + i;
    struct token path = next_token(lexer);
    if (path.type != WORD) {
        write_string(2, path.type == END ? "A path is required.\n" : "sh: syntax error.\n");
        shell->status = 1;
        return true;
    }

    struct pipeline pipeline;
    pipeline.count = 1;
    pipeline.background = false;
    struct command *stage = &pipeline.stages[0];
    init_command(stage);
    stage->argc = 3;
    stage->argv[0] = "write";
    stage->argv[1] = path.text;
    stage->argv[2] = skip_spaces(lexer->cursor);
    stage->argv[3] = 0;
    shell->status = execute_pipeline(shell, &pipeline);
    return true;
}

static void execute_line(struct shell *shell, const char *line)
{
    reap_background();
    struct lexer lexer;
    lexer.cursor = line;
    lexer.used = 0;
    if (!verbatim_write(shell, &lexer)) {
        struct pipeline pipeline;
        while (!shell->exiting) {
            lexer.used = 0;
            if (!parse_pipeline(&lexer, &pipeline)) {
                shell->status = 1;
                break;
            }
            if (!pipeline.count)
                break;
            shell->status = execute_pipeline(shell, &pipeline);
            reap_background();
        }
    }
}

struct script_input {
    int fd;
    unsigned next, available;
    bool skip_lf, shared;
    char buffer[SCRIPT_BUFFER];
};

static int script_byte(struct script_input *input)
{
    while (true) {
        if (input->next == input->available) {
            /* With sh reading commands on fd 0, a child can consume the
               remaining stdin. Advance only through the current command. */
            unsigned capacity = input->shared ? 1 : sizeof(input->buffer);
            long length = fd_read(input->fd, input->buffer, capacity);
            if (length <= 0)
                return length ? -2 : -1;
            input->available = length;
            input->next = 0;
        }
        unsigned char c = input->buffer[input->next++];
        bool ignore = input->skip_lf && c == '\n';
        input->skip_lf = c == '\r';
        if (!ignore)
            return c;
    }
}

static int script(struct shell *shell, int fd, bool shared)
{
    struct script_input input;
    input.fd = fd;
    input.next = 0;
    input.available = 0;
    input.skip_lf = false;
    input.shared = shared;

    char line[LINE_CAPACITY];
    unsigned length = 0;
    bool overflow = false;
    while (!shell->exiting) {
        int c = script_byte(&input);
        if (c == -2) {
            write_string(2, "sh: cannot read script.\n");
            return 1;
        }
        if (c == '\n' || c == '\r' || c == -1) {
            if (overflow) {
                write_string(2, "Line too long.\n");
                shell->status = 1;
            } else if (length) {
                line[length] = 0;
                execute_line(shell, line);
            }
            if (c == -1)
                break;
            length = 0;
            overflow = false;
        } else if (length < sizeof(line) - 1 && c) {
            line[length++] = c;
        } else {
            overflow = true;
        }
    }
    return shell->status;
}

static int interactive(struct shell *shell)
{
    char line[LINE_CAPACITY];
    unsigned length = 0;
    bool overflow = false;
    process_foreground(0);
    if (write_string(1, "solin# "))
        shell_ready();
    while (!shell->exiting) {
        unsigned char c;
        if (fd_read(0, &c, 1) != 1)
            break;
        if (c == '\r' || c == '\n' || c == 3) {
            write_string(1, "\n");
            if (c != 3) {
                if (overflow) {
                    write_string(2, "Line too long.\n");
                    shell->status = 1;
                } else {
                    line[length] = 0;
                    execute_line(shell, line);
                }
            }
            length = 0;
            overflow = false;
            if (!shell->exiting)
                write_string(1, "solin# ");
        } else if (c == 4 && !length && !overflow) {
            write_string(1, "\n");
            break;
        } else if (c == '\b' || c == 127) {
            if (length && !overflow) {
                --length;
                write_string(1, "\b \b");
            }
        } else if (!overflow && (c == '\t' || (c >= ' ' && c <= '~'))) {
            if (length == sizeof(line) - 1) {
                overflow = true;
                write_string(1, "\a");
            } else {
                line[length++] = c;
                write_all(1, &c, 1);
            }
        }
    }
    return shell->status;
}

int main(int argc, char **argv)
{
    struct shell shell = {0};
    long input = fd_isatty(0);
    shell.stdin_fd = input < 0 ? -1 : 0;
    if (argc == 1) {
        shell.interactive = input > 0;
        if (input < 0)
            return 0;
        return shell.interactive ? interactive(&shell) : script(&shell, 0, true);
    }
    if (argc == 3 && equals(argv[1], "-c")) {
        execute_line(&shell, argv[2]);
        return shell.status;
    }
    if (argc != 2) {
        write_string(2, "Usage: sh [SCRIPT] or sh -c COMMAND\n");
        return 1;
    }

    int fd = fd_open(argv[1], SOLIN_FD_RDONLY);
    if (fd < 0) {
        print_file_error(fd);
        return 1;
    }
    int result = script(&shell, fd, false);
    fd_close(fd);
    return result;
}
