#include "api.h"
#include <stdbool.h>

static void print_uint(unsigned value)
{
    char digits[10];
    char *end = digits + sizeof(digits);
    char *start = end;
    do {
        *--start = '0' + value % 10;
        value /= 10;
    } while (value);
    console_write(start, end - start);
}

static void show_file(const struct solin_file_info_long *info, bool details)
{
    if (details) {
        print(info->kind == SOLIN_FILE_DIRECTORY ? "dir  " :
              info->kind == SOLIN_FILE_EXECUTABLE ? "exec " : "file ");
        print_uint(info->modified);
        print(" ");
    }
    print(info->name);
    print(info->kind == SOLIN_FILE_DIRECTORY ? "/\n" : "\n");
}

int main(int argc, char **argv)
{
    bool details = argc > 1 && argv[1][0] == '-' && argv[1][1] == 'l' && argv[1][2] == 0;
    int path_arg = 1 + details;
    if (argc > path_arg + 1) {
        print("Expected a single path.\n");
        return 1;
    }
    const char *path = argc > path_arg ? argv[path_arg] : ".";
    struct solin_file_info_long info;
    long result = file_stat_long(path, &info, SOLIN_FILE_SELF);
    if (result > 0) {
        if (info.kind != SOLIN_FILE_DIRECTORY) {
            show_file(&info, details);
            return 0;
        }
        for (unsigned i = 0; (result = file_stat_long(path, &info, i)) > 0; ++i)
            show_file(&info, details);
    }
    if (result < 0) {
        print_file_error(result);
        return 1;
    }
    return 0;
}
