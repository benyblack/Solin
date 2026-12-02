#ifndef SOLIN_STORE_H
#define SOLIN_STORE_H

#include <stdbool.h>
#include <stdint.h>

enum { NAME_SIZE = 32, LINE_SIZE = 192, FILE_COUNT = 16, PROGRAM_MAX = 16384 };
struct file { char name[NAME_SIZE], text[LINE_SIZE]; };

bool store_load(void);
const struct file *store_files(void);
bool store_set(unsigned slot, const char *name, const char *text);
unsigned store_program_size(unsigned slot);
bool store_read_program(unsigned slot, uint8_t buffer[PROGRAM_MAX]);

#ifdef SOLIN_IMAGE_TOOL
enum { LEGACY_BYTES = 8192, DISK_BYTES = LEGACY_BYTES + 2 * FILE_COUNT * PROGRAM_MAX };
bool store_install(unsigned slot, const char *name, uint8_t buffer[PROGRAM_MAX], unsigned size);
#endif
#endif
