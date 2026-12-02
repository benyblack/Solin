/* Solin's freestanding C compiler driver. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "api.h"
#include "tinycc/libtcc.h"

static int usage(bool user)
{
    if (user)
        fputs("Usage: cc --user [-DNAME=VALUE] [-I PATH] [-c] INPUT.c -o OUTPUT\n", stderr);
    else
        fputs("Usage: cc --kernel [-DNAME=VALUE] [-I PATH] -c INPUT.c -o OUTPUT.o\n", stderr);
    return 1;
}

static bool run(const char *path, const char *args[], unsigned argc)
{
    int status;
    const struct solin_spawn_options options = {0, 1, 2, SOLIN_SPAWN_SAME_GROUP, 0};
    long pid = process_spawn(path, argc, args, &options);
    if (pid > 0 && process_wait(pid, &status, 0) == pid)
        return status == 0;
    fprintf(stderr, "cc: cannot run %s\n", path);
    return false;
}

static bool scratch_dir(char path[], size_t capacity, const char *output)
{
    const char *slash = strrchr(output, '/');
    const char *name = slash ? slash + 1 : output;
    char buffer[SOLIN_PATH_MAX];
    const char *parent = ".";
    if (slash && (size_t)(name - output) < sizeof(buffer)) {
        memcpy(buffer, output, name - output);
        buffer[name - output] = 0;
        parent = buffer;
    }
    struct solin_file_info info;
    if (!*name || (size_t)(name - output) >= sizeof(buffer) ||
        file_stat(parent, &info, SOLIN_FILE_SELF) != 1 || info.kind != SOLIN_FILE_DIRECTORY) {
        fputs("cc: invalid output directory\n", stderr);
        return false;
    }
    for (unsigned attempt = 0; attempt < 256; ++attempt) {
        snprintf(path, capacity, "/.cc-%02x", attempt);
        if (!strcmp(path + 1, name))
            continue;
        long result = file_mkdir(path);
        if (result == 0)
            return true;
        if (result != SOLIN_FILE_EXISTS)
            break;
    }
    fputs("cc: cannot create temporary directory\n", stderr);
    return false;
}

static int user_program(TCCState *compiler, const char *output)
{
    char directory[sizeof("/.cc-00")], object[32], start[32], memory[32];
    if (!scratch_dir(directory, sizeof(directory), output))
        return 1;
    snprintf(object, sizeof(object), "%s/main.o", directory);
    snprintf(start, sizeof(start), "%s/start.o", directory);
    snprintf(memory, sizeof(memory), "%s/memory.o", directory);
    const char *as[] = {"as", "--cpp", "/user/start.S", "-o", start};
    const char *cc[] = {"--user", "-c", "/kernel/memory.c", "-o", memory};
    const char *ld[] = {"ld", "-u", output, start, object, memory};
    bool linked = !tcc_output_file(compiler, object) &&
                  run("/bin/as", as, sizeof(as) / sizeof(*as)) &&
                  run("/bin/kcc", cc, sizeof(cc) / sizeof(*cc)) &&
                  run("/bin/elfld", ld, sizeof(ld) / sizeof(*ld));
    file_remove(memory);
    file_remove(start);
    file_remove(object);
    file_remove(directory);
    return !linked;
}

int main(int argc, char **argv)
{
    TCCState *compiler = tcc_new();
    const char *input = NULL, *output = NULL;
    bool user = argc && !strcmp(argv[0], "--user"), object_only = false;
    int result;

    for (int i = 1; i < argc; ++i) {
        const char *argument = argv[i];
        if (!strncmp(argument, "-D", 2) && argument[2])
            tcc_define_symbol(compiler, argument + 2, NULL);
        else if (!strncmp(argument, "-I", 2) && argument[2])
            tcc_add_include_path(compiler, argument + 2);
        else if (!strcmp(argument, "-I") && i + 1 < argc)
            tcc_add_include_path(compiler, argv[++i]);
        else if (!strcmp(argument, "-c") && !object_only)
            object_only = true;
        else if (!strcmp(argument, "-o") && !output && i + 1 < argc)
            output = argv[++i];
        else if (argument[0] != '-' && !input)
            input = argument;
        else
            goto done;
    }
    if (!input || !output || !strcmp(output, "-") || (!user && !object_only))
        goto done;
    if (tcc_set_output_type(compiler, TCC_OUTPUT_OBJ) || tcc_add_file(compiler, input))
        result = 1;
    else if (object_only)
        result = tcc_output_file(compiler, output) != 0;
    else
        result = user_program(compiler, output);
    tcc_delete(compiler);
    return result;

done:
    tcc_delete(compiler);
    return usage(user);
}
