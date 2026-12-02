#ifndef SOLIN_USER_API_H
#define SOLIN_USER_API_H

#include "user_abi.h"

long console_write(const char *text, unsigned long length);
/* Foreground input returns available bytes, blocking until at least one arrives. */
long console_read(char *buf, unsigned long cap);
long process_list(void);
void *user_alloc(unsigned long bytes);

/* File calls return byte counts, or a negative solin_file_error. Reads return
   the entire file without a terminator. Writes take data (0) or an ELF (1). */
long file_read(const char *path, void *buf, unsigned long cap);
long file_write(const char *path, const void *buf, unsigned long size, unsigned long flags);
/* Directory entries are NUL-terminated. Both indexed calls return 0 at end. */
long dir_entry(const char *path, unsigned index, char *buf, unsigned cap);
/* Query the named entry with SOLIN_FILE_SELF, or a numbered directory child.
   Returns 1 and fills info on success. */
long file_stat(const char *path, struct solin_file_info *info, unsigned index);

static inline void print(const char *text)
{
    const char *end = text;
    while (*end)
        ++end;
    console_write(text, end - text);
}

static inline void print_file_error(long error)
{
    switch (error) {
    case SOLIN_FILE_MISSING: print("File not found.\n"); break;
    case SOLIN_FILE_PARENT_MISSING: print("Directory not found.\n"); break;
    case SOLIN_FILE_NOT_DIRECTORY: print("Not a directory.\n"); break;
    case SOLIN_FILE_IS_DIRECTORY: print("Is a directory.\n"); break;
    case SOLIN_FILE_NAME_TOO_LONG: print("Path component exceeds 31 characters.\n"); break;
    case SOLIN_FILE_BUFFER_SMALL: print("File or directory entry exceeds the buffer size.\n"); break;
    case SOLIN_FILE_FULL: print("Storage is full.\n"); break;
    case SOLIN_FILE_BAD_EXECUTABLE: print("Unsupported Solin executable.\n"); break;
    case SOLIN_FILE_IO: print("File I/O failed. Check the disk.\n"); break;
    default: print("Invalid path or buffer.\n"); break;
    }
}

#endif
