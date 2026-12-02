#include "stream.h"

enum { LINE_LIMIT = 512 * 1024, CHUNK = 1024 };

static bool matches(const char *line, unsigned long length,
                    const char *pattern, unsigned long size)
{
    if (size > length)
        return false;
    for (unsigned long offset = 0; offset <= length - size; ++offset) {
        unsigned long i = 0;
        while (i < size && line[offset + i] == pattern[i])
            ++i;
        if (i == size)
            return true;
    }
    return false;
}

static bool print_match(const char *line, unsigned long length,
                        bool numbered, unsigned long number)
{
    if (numbered) {
        char label[21];
        char *end = label + sizeof(label);
        end[-1] = ':';
        char *start = format_unsigned(end - 1, number);
        if (!write_all(1, start, end - start))
            return false;
    }
    return write_all(1, line, length) && write_string(1, "\n");
}

static int filter(int fd, const char *pattern, bool inverse, bool numbered, char *line)
{
    unsigned long size = 0;
    while (pattern[size])
        ++size;

    unsigned long length = 0;
    unsigned long number = 1;
    bool found = false;
    char chunk[CHUNK];
    for (;;) {
        long count = fd_read(fd, chunk, sizeof(chunk));
        if (count < 0) {
            print_file_error(count);
            return 2;
        }
        for (long i = 0; i < count; ++i) {
            if (chunk[i] == '\n') {
                if (matches(line, length, pattern, size) != inverse) {
                    if (!print_match(line, length, numbered, number))
                        return 2;
                    found = true;
                }
                length = 0;
                ++number;
            } else {
                if (length == LINE_LIMIT) {
                    write_string(2, "grep: line exceeds 512 KiB.\n");
                    return 2;
                }
                line[length++] = chunk[i];
            }
        }
        if (!count)
            break;
    }
    if (length && matches(line, length, pattern, size) != inverse) {
        if (!print_match(line, length, numbered, number))
            return 2;
        found = true;
    }
    return found ? 0 : 1;
}

int main(int argc, char **argv)
{
    bool inverse = false, numbered = false;
    int arg = 1;
    for (; arg < argc && argv[arg][0] == '-' && argv[arg][1]; ++arg) {
        const char *option = argv[arg] + 1;
        if (option[0] == '-' && !option[1]) {
            ++arg;
            break;
        }
        while (*option) {
            if (*option == 'v')
                inverse = true;
            else if (*option == 'n')
                numbered = true;
            else
                goto usage;
            ++option;
        }
    }
    if (argc - arg < 1 || argc - arg > 2)
        goto usage;

    int fd = 0;
    if (argc - arg == 2 && !(argv[arg + 1][0] == '-' && !argv[arg + 1][1])) {
        fd = fd_open(argv[arg + 1], SOLIN_FD_RDONLY);
        if (fd < 0) {
            print_file_error(fd);
            return 2;
        }
    }
    char *line = user_alloc(LINE_LIMIT);
    int status;
    if (line) {
        status = filter(fd, argv[arg], inverse, numbered, line);
    } else {
        write_string(2, "grep: out of memory.\n");
        status = 2;
    }
    if (fd != 0)
        fd_close(fd);
    return status;

usage:
    write_string(2, "Usage: grep [-nv] PATTERN [FILE]\n");
    return 2;
}
