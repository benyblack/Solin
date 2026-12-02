#ifndef SOLIN_PROGRAM_H
#define SOLIN_PROGRAM_H

#include "program_format.h"

bool program_parse(const uint8_t *image, size_t size, struct program *program);
bool program_parse_interpreter(const uint8_t *image, size_t size, uintptr_t base,
                               struct program *program);
#endif
