#include "stream.h"

enum { LINES = 1, WORDS = 2, BYTES = 4 };

static bool space(unsigned char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

static int count_stream(int fd, unsigned flags)
{
    unsigned long lines = 0, words = 0, bytes = 0;
    bool in_word = false;
    unsigned char buffer[1024];
    for (;;) {
        long count = fd_read(fd, buffer, sizeof(buffer));
        if (count < 0) {
            print_file_error(count);
            return 1;
        }
        if (!count)
            break;
        bytes += count;
        for (long i = 0; i < count; ++i) {
            bool word = !space(buffer[i]);
            words += word && !in_word;
            lines += buffer[i] == '\n';
            in_word = word;
        }
    }

    char output[63];
    char *end = output + sizeof(output);
    *--end = '\n';
    const unsigned long counts[] = {lines, words, bytes};
    for (int i = 2; i >= 0; --i) {
        unsigned field = 1u << i;
        if (!(flags & field))
            continue;
        end = format_unsigned(end, counts[i]);
        if (flags & (field - 1))
            *--end = ' ';
    }
    return !write_all(1, end, output + sizeof(output) - end);
}

int main(int argc, char **argv)
{
    unsigned flags = 0;
    int arg = 1;
    for (; arg < argc && argv[arg][0] == '-' && argv[arg][1]; ++arg) {
        const char *option = argv[arg] + 1;
        if (option[0] == '-' && !option[1]) {
            ++arg;
            break;
        }
        while (*option) {
            if (*option == 'l')
                flags |= LINES;
            else if (*option == 'w')
                flags |= WORDS;
            else if (*option == 'c')
                flags |= BYTES;
            else
                goto usage;
            ++option;
        }
    }
    if (argc - arg > 1)
        goto usage;

    int fd = 0;
    if (arg < argc && !(argv[arg][0] == '-' && !argv[arg][1])) {
        fd = fd_open(argv[arg], SOLIN_FD_RDONLY);
        if (fd < 0) {
            print_file_error(fd);
            return 1;
        }
    }
    int status = count_stream(fd, flags ? flags : LINES | WORDS | BYTES);
    if (fd != 0)
        fd_close(fd);
    return status;

usage:
    write_string(2, "Usage: wc [-lwc] [FILE]\n");
    return 1;
}
