#include "program.h"

bool program_parse(const uint8_t *image, size_t size, struct program *program)
{
    return solin_program_parse(image, size, program);
}
