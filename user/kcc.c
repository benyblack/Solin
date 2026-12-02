/* Solin's freestanding kernel C object compiler. */
#include <stdio.h>
#include <string.h>
#include "tinycc/libtcc.h"

static int usage(void)
{
    fputs("Usage: cc --kernel [-DNAME=VALUE] [-I PATH] -c INPUT.c -o OUTPUT.o\n", stderr);
    return 1;
}

int main(int argc, char **argv)
{
    TCCState *compiler = tcc_new();
    const char *input = NULL, *output = NULL;
    int result = 1;

    for (int i = 1; i < argc; ++i) {
        const char *argument = argv[i];
        if (!strncmp(argument, "-D", 2) && argument[2])
            tcc_define_symbol(compiler, argument + 2, NULL);
        else if (!strncmp(argument, "-I", 2) && argument[2])
            tcc_add_include_path(compiler, argument + 2);
        else if (!strcmp(argument, "-I") && i + 1 < argc)
            tcc_add_include_path(compiler, argv[++i]);
        else if (!strcmp(argument, "-c") && !input && i + 1 < argc)
            input = argv[++i];
        else if (!strcmp(argument, "-o") && !output && i + 1 < argc)
            output = argv[++i];
        else
            goto done;
    }
    if (!input || !output || !strcmp(input, "-") || !strcmp(output, "-"))
        goto done;
    result = tcc_set_output_type(compiler, TCC_OUTPUT_OBJ) ||
             tcc_add_file(compiler, input) || tcc_output_file(compiler, output);
    tcc_delete(compiler);
    return result;

done:
    tcc_delete(compiler);
    return usage();
}
