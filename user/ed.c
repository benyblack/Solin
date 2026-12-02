#include "api.h"

enum { TEXT_LIMIT = 49152, LINE_CAPACITY = 1024 };

struct editor {
    char *data;
    unsigned long size;
    char path[SOLIN_PATH_MAX];
    int dirty;
};

static unsigned long text_length(const char *text)
{
    const char *end = text;
    while (*end)
        ++end;
    return end - text;
}

static int set_path(struct editor *editor, const char *path)
{
    unsigned long length = text_length(path);
    if (!length || length >= sizeof(editor->path))
        return 0;
    for (unsigned long i = 0; i <= length; ++i)
        editor->path[i] = path[i];
    return 1;
}

static int load(struct editor *editor)
{
    struct solin_file_info_long info;
    long result = file_stat_long(editor->path, &info, SOLIN_FILE_SELF);
    if (result == SOLIN_FILE_MISSING)
        return 1;
    if (result < 0) {
        print_file_error(result);
        return 0;
    }
    if (info.kind != SOLIN_FILE_DATA) {
        print("ed: expected a text file.\n");
        return 0;
    }
    result = file_read(editor->path, editor->data, TEXT_LIMIT);
    if (result < 0) {
        print_file_error(result);
        return 0;
    }
    editor->size = result;
    for (unsigned long i = 0; i < editor->size; ++i) {
        if (!editor->data[i]) {
            print("ed: file contains a NUL byte.\n");
            return 0;
        }
    }
    return 1;
}

static long get_line(char *line)
{
    unsigned long size = 0;
    unsigned long excess = 0;
    for (;;) {
        char c;
        if (console_read(&c, 1) != 1)
            return -1;
        if (c == '\r' || c == '\n') {
            print("\n");
            line[size] = 0;
            return excess ? -2 : (long)size;
        }
        if (c == '\b' || c == 127) {
            if (excess)
                --excess;
            else if (size) {
                --size;
                print("\b \b");
            }
        } else if (c == '\t' || (unsigned char)c >= 32) {
            if (size == LINE_CAPACITY - 1) {
                ++excess;
                continue;
            }
            line[size++] = c;
            console_write(&c, 1);
        }
    }
}

static void show_decimal(unsigned long number)
{
    char digits[20];
    unsigned long place = sizeof(digits);
    do {
        digits[--place] = '0' + number % 10;
        number /= 10;
    } while (number);
    console_write(digits + place, sizeof(digits) - place);
}

static unsigned long line_end(const struct editor *editor, unsigned long start)
{
    while (start < editor->size)
        if (editor->data[start++] == '\n')
            break;
    return start;
}

static void show_text(const struct editor *editor, int numbered)
{
    unsigned long count = 1;
    for (unsigned long start = 0; start < editor->size;) {
        unsigned long end = line_end(editor, start);
        if (numbered) {
            show_decimal(count++);
            print("\t");
        }
        console_write(editor->data + start, end - start);
        if (editor->data[end - 1] != '\n')
            print("\n");
        start = end;
    }
}

static unsigned long line_start(const struct editor *editor, const char *arg)
{
    unsigned long line = 0;
    while (*arg >= '0' && *arg <= '9' && line <= TEXT_LIMIT)
        line = line * 10 + *arg++ - '0';
    if (*arg || !line || line > TEXT_LIMIT)
        return TEXT_LIMIT + 1;
    unsigned long start = 0;
    while (--line && start < editor->size)
        start = line_end(editor, start);
    return start < editor->size && !line ? start : TEXT_LIMIT + 1;
}

static int insert(struct editor *editor, unsigned long place)
{
    char line[LINE_CAPACITY];
    for (;;) {
        long size = get_line(line);
        if (size == -1)
            return 0;
        if (size == -2) {
            print("ed: line exceeds 1023 bytes.\n");
            continue;
        }
        if (size == 1 && line[0] == '.')
            return 1;
        unsigned long prefix = place && editor->data[place - 1] != '\n';
        unsigned long added = prefix + size + 1;
        if (added > TEXT_LIMIT - editor->size) {
            print("ed: text exceeds 48 KiB.\n");
            continue;
        }
        for (unsigned long end = editor->size; end > place; --end)
            editor->data[end - 1 + added] = editor->data[end - 1];
        if (prefix)
            editor->data[place++] = '\n';
        for (long i = 0; i < size; ++i)
            editor->data[place++] = line[i];
        editor->data[place++] = '\n';
        editor->size += added;
        editor->dirty = 1;
    }
}

static void remove_line(struct editor *editor, unsigned long start)
{
    unsigned long end = line_end(editor, start);
    for (unsigned long i = end; i < editor->size; ++i)
        editor->data[start + i - end] = editor->data[i];
    editor->size -= end - start;
    editor->dirty = 1;
}

static void help(void)
{
    print("p  print text            n  print numbered lines\n"
          "a  append                i N  insert before line N\n"
          "d N  delete line N       .  finish inserting text\n"
          "w [PATH]  save            q  quit    Q  discard edits\n");
}

int main(int argc, char **argv)
{
    struct editor editor;
    editor.size = 0;
    editor.dirty = 0;
    if (argc != 2 || !set_path(&editor, argv[1])) {
        print("Usage: ed PATH\n");
        return 1;
    }
    editor.data = user_alloc(TEXT_LIMIT);
    if (!editor.data) {
        print("ed: out of memory\n");
        return 1;
    }
    if (!load(&editor))
        return 1;

    char command[LINE_CAPACITY];
    for (;;) {
        print("ed> ");
        long size = get_line(command);
        if (size == -1)
            return 1;
        if (size == -2) {
            print("ed: command too long.\n");
            continue;
        }
        if (!size)
            continue;
        char *argument = command + 1;
        if (*argument && *argument != ' ') {
            print("ed: enter h for commands.\n");
            continue;
        }
        while (*argument == ' ')
            ++argument;
        if (command[0] == 'w') {
            const char *path = *argument ? argument : editor.path;
            if (text_length(path) >= sizeof(editor.path)) {
                print("ed: path too long.\n");
                continue;
            }
            long saved = file_write(path, editor.data, editor.size, 0);
            if (saved < 0)
                print_file_error(saved);
            else if ((unsigned long)saved != editor.size)
                print("ed: incomplete write.\n");
            else {
                if (*argument)
                    set_path(&editor, path);
                editor.dirty = 0;
                show_decimal(editor.size);
                print(" bytes written.\n");
            }
        } else if (command[0] == 'i' || command[0] == 'd') {
            unsigned long start = line_start(&editor, argument);
            if (start > editor.size)
                print("ed: no such line.\n");
            else if (command[0] == 'd')
                remove_line(&editor, start);
            else if (!insert(&editor, start))
                return 1;
        } else if (*argument) {
            print("ed: unexpected argument.\n");
        } else if (command[0] == 'p' || command[0] == 'n') {
            show_text(&editor, command[0] == 'n');
        } else if (command[0] == 'a') {
            if (!insert(&editor, editor.size))
                return 1;
        } else if (command[0] == 'Q' || (command[0] == 'q' && !editor.dirty)) {
            return 0;
        } else if (command[0] == 'q') {
            print("ed: unsaved changes. Enter w to save or Q to discard.\n");
        } else if (command[0] == 'h') {
            help();
        } else {
            print("ed: enter h for commands.\n");
        }
    }
}
