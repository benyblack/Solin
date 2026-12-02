#include "api.h"

int main(int argc, char **argv)
{
    if (argc != 2) {
        print(argc < 2 ? "A path is required.\n" : "Expected a single path.\n");
        return 1;
    }

    struct solin_file_info info;
    long result = file_stat(argv[1], &info, SOLIN_FILE_SELF);
    if (result < 0) {
        print_file_error(result);
        return 1;
    }
    if (info.kind == SOLIN_FILE_DIRECTORY) {
        print_file_error(SOLIN_FILE_IS_DIRECTORY);
        return 1;
    }
    if (info.kind == SOLIN_FILE_EXECUTABLE) {
        print("Executable file.\n");
        return 1;
    }
    if (!info.size)
        return 0;
    char *data = user_alloc(info.size);
    if (!data) {
        print("Out of memory.\n");
        return 1;
    }
    long bytes = file_read(argv[1], data, info.size);
    if (bytes < 0) {
        print_file_error(bytes);
        return 1;
    }
    for (long offset = 0; offset < bytes;) {
        long remaining = bytes - offset;
        long chunk = remaining < 1024 ? remaining : 1024;
        if (console_write(data + offset, chunk) != chunk)
            return 1;
        offset += chunk;
    }
    if (bytes && data[bytes - 1] != '\n')
        print("\n");
    return 0;
}
