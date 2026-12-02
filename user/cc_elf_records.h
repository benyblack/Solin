#ifndef SOLIN_CC_ELF_RECORDS_H
#define SOLIN_CC_ELF_RECORDS_H

#include "cc_elf.h"

static void object_section(char *header, long name, long type, long flags, long offset,
                           long size, long link, long info, long align, long stride)
{
    elf_put(header, name, 4);
    elf_put(header + 4, type, 4);
    elf_put(header + 8, flags, 8);
    elf_put(header + 24, offset, 8);
    elf_put(header + 32, size, 8);
    elf_put(header + 40, link, 4);
    elf_put(header + 44, info, 4);
    elf_put(header + 48, align, 8);
    elf_put(header + 56, stride, 8);
}

static void object_symbol(char *entry, long name, long info, long section, long value)
{
    elf_put(entry, name, 4);
    entry[4] = (char)info;
    elf_put(entry + 6, section, 2);
    elf_put(entry + 8, value, 8);
}

static void object_reloc(char *entry, long offset, long type, long symbol, long addend)
{
    elf_put(entry, offset, 8);
    elf_put(entry + 8, type, 4);
    elf_put(entry + 12, symbol, 4);
    elf_put(entry + 16, addend, 8);
}

#endif
