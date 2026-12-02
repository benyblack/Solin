#include "program.h"

bool program_parse(const uint8_t *image, size_t size, struct program *program)
{
    return solin_program_parse(image, size, program);
}

bool program_parse_interpreter(const uint8_t *image, size_t size, uintptr_t base,
                               struct program *program)
{
    Elf64_Ehdr elf;
    return program_elf_header(image, size, &elf) &&
           program_parse_linux(image, size, &elf, base, true, program);
}
