#ifndef SOLIN_STORE_H
#define SOLIN_STORE_H

#include <stdbool.h>
#include <stdint.h>

enum { NAME_SIZE = 32, LINE_SIZE = 192, FILE_COUNT = 16, PROGRAM_MAX = 16384 };
enum { ROOT_SLOT = FILE_COUNT, NO_SLOT };
struct path { unsigned parent, slot; char name[NAME_SIZE]; bool directory_alias; };
struct file { char name[NAME_SIZE], text[LINE_SIZE]; };

bool store_load(void);
const struct file *store_files(void);
const char *store_lookup(const char *name, bool allow_directory_suffix, struct path *path);
unsigned store_parent(unsigned slot);
bool store_directory(unsigned slot);
uint32_t store_modified(unsigned slot);
bool store_full(void);
bool store_has_children(unsigned slot);
bool store_put(const struct path *path, const char *text, bool directory, uint32_t now);
bool store_touch(unsigned slot, uint32_t now);
bool store_remove(unsigned slot);
unsigned store_program_size(unsigned slot);
bool store_read_program(unsigned slot, uint8_t buffer[PROGRAM_MAX]);

#ifdef SOLIN_IMAGE_TOOL
enum { LEGACY_BYTES = 8192, DISK_BYTES = LEGACY_BYTES + 2 * FILE_COUNT * PROGRAM_MAX };
bool store_install(const struct path *path, uint8_t buffer[PROGRAM_MAX], unsigned size, uint32_t now);
#endif
#endif
