#ifndef SOLIN_CC_EXEC_H
#define SOLIN_CC_EXEC_H

#include "cc_elf.h"

enum {
    LINK_START_SIZE = 16,
    LINK_TEXT_FILE_START = 176 /* ELF header and two program headers */
};

static void link_segment(char *header, long flags, long used, long memory,
                         long file_offset, long address)
{
    elf_put(header, 1, 4);
    elf_put(header + 4, flags, 4);
    elf_put(header + 8, file_offset, 8);
    elf_put(header + 16, address, 8);
    elf_put(header + 24, address, 8);
    elf_put(header + 32, used, 8);
    elf_put(header + 40, memory, 8);
    elf_put(header + 48, 8, 8);
}

static long link_exec_size(long text, long rodata)
{
    return elf_align(LINK_TEXT_FILE_START + text, 8) + rodata;
}

static void link_startup(char *image, long text, long rodata, long data, long main_address)
{
    long data_file;
    data_file = elf_align(LINK_TEXT_FILE_START + text, 8);
    elf_clear(image, LINK_TEXT_FILE_START);
    elf_header(image, ELF_EXEC);
    elf_put(image + 24, ELF_TEXT_ADDR, 8);
    elf_put(image + 32, ELF_HEADER, 8);
    elf_put(image + 54, ELF_PROGRAM, 2);
    elf_put(image + 56, 2, 2);
    link_segment(image + ELF_HEADER, 5, text, text, LINK_TEXT_FILE_START, ELF_TEXT_ADDR);
    link_segment(image + ELF_HEADER + ELF_PROGRAM, 6, rodata, data, data_file, ELF_DATA_ADDR);
    elf_put(image + LINK_TEXT_FILE_START, 37 * (long)67108864 + (main_address - ELF_TEXT_ADDR) / 4, 4);
    elf_put(image + LINK_TEXT_FILE_START + 4, 1684 * (long)2097152 + 72, 4); /* mov x8, #2 */
    elf_put(image + LINK_TEXT_FILE_START + 8, 0x6a000000 * (long)2 + 1, 4); /* svc #0 */
    elf_put(image + LINK_TEXT_FILE_START + 12, 0x6a100000 * (long)2, 4); /* brk #0 */
}

#endif
