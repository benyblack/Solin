#ifndef SOLIN_STORE_H
#define SOLIN_STORE_H

#include <stdbool.h>

enum { NAME_SIZE = 32, LINE_SIZE = 192, FILE_COUNT = 16 };
struct file { char name[NAME_SIZE], text[LINE_SIZE]; };

bool store_load(void);
const struct file *store_files(void);
bool store_set(unsigned slot, const char *name, const char *text);
#endif
