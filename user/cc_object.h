#ifndef SOLIN_CC_OBJECT_H
#define SOLIN_CC_OBJECT_H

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

static long pack_object(char *image, long capacity, const char *text, long text_size,
                        const char *rodata, long rodata_size, long bss_size,
                        const long *symbols, long symbol_count, const long *relocs,
                        long reloc_count)
{
    long text_at;
    long rodata_at;
    long reloc_at;
    long reloc_bytes;
    long symbols_at;
    long symbol_bytes;
    long strings_at;
    long string_bytes;
    long names_at;
    long sections_at;
    long size;
    long i;
    long symbol;
    long kind;
    long addend;
    long offset;
    char *sections;
    const char *names;
    const long *record;
    names = "\0.text\0.rodata\0.bss\0.rela.text\0.symtab\0.strtab\0.shstrtab";
    text_at = ELF_HEADER;
    rodata_at = elf_align(text_at + text_size, 8);
    reloc_at = elf_align(rodata_at + rodata_size, 8);
    reloc_bytes = 0;
    i = 0;
    while (i < reloc_count) {
        record = relocs + i * OBJ_REL_FIELDS;
        reloc_bytes = reloc_bytes + ELF_RELA;
        if (record[OBJ_REL_KIND] == OBJ_ADDRESS32)
            reloc_bytes = reloc_bytes + ELF_RELA;
        i = i + 1;
    }
    symbols_at = reloc_at + reloc_bytes;
    symbol_bytes = (symbol_count + 4) * ELF_SYMBOL;
    strings_at = symbols_at + symbol_bytes;
    string_bytes = 1;
    i = 0;
    while (i < symbol_count) {
        string_bytes = string_bytes + symbols[i * OBJ_SYM_FIELDS + OBJ_SYM_LENGTH] + 1;
        i = i + 1;
    }
    names_at = strings_at + string_bytes;
    sections_at = elf_align(names_at + 57, 8);
    size = sections_at + OBJ_SECTIONS * ELF_SECTION;
    if (size > ELF_FILE_LIMIT || (image && size > capacity))
        return -1;
    if (!image)
        return size;

    elf_clear(image, size);
    elf_header(image, ELF_REL);
    elf_put(image + 40, sections_at, 8);
    elf_put(image + 58, ELF_SECTION, 2);
    elf_put(image + 60, OBJ_SECTIONS, 2);
    elf_put(image + 62, OBJ_SHSTRTAB, 2);

    elf_copy(image + text_at, text, text_size);
    elf_copy(image + rodata_at, rodata, rodata_size);
    elf_copy(image + names_at, names, 57);

    sections = image + sections_at;
    object_section(sections + OBJ_TEXT * ELF_SECTION, 1, 1, 6, text_at, text_size, 0, 0, 4, 0);
    object_section(sections + OBJ_RODATA * ELF_SECTION, 7, 1, 2, rodata_at, rodata_size, 0, 0, 8, 0);
    object_section(sections + OBJ_BSS * ELF_SECTION, 15, 8, 3, reloc_at, bss_size, 0, 0, 8, 0);
    object_section(sections + OBJ_RELA * ELF_SECTION, 20, 4, 64, reloc_at, reloc_bytes,
                   OBJ_SYMTAB, OBJ_TEXT, 8, ELF_RELA);
    object_section(sections + OBJ_SYMTAB * ELF_SECTION, 31, 2, 0, symbols_at, symbol_bytes,
                   OBJ_STRTAB, 4, 8, ELF_SYMBOL);
    object_section(sections + OBJ_STRTAB * ELF_SECTION, 39, 3, 0, strings_at, string_bytes, 0, 0, 1, 0);
    object_section(sections + OBJ_SHSTRTAB * ELF_SECTION, 47, 3, 0, names_at, 57, 0, 0, 1, 0);

    i = 1;
    while (i < 4) {
        object_symbol(image + symbols_at + i * ELF_SYMBOL, 0, 3, i, 0);
        i = i + 1;
    }
    string_bytes = 1;
    i = 0;
    while (i < symbol_count) {
        record = symbols + i * OBJ_SYM_FIELDS;
        kind = record[OBJ_SYM_ARITY] < 0 ? 17 : 18;
        object_symbol(image + symbols_at + (i + 4) * ELF_SYMBOL, string_bytes, kind,
                      record[OBJ_SYM_SECTION], record[OBJ_SYM_VALUE]);
        elf_copy(image + strings_at + string_bytes, (const char *)record[OBJ_SYM_NAME],
                 record[OBJ_SYM_LENGTH]);
        string_bytes = string_bytes + record[OBJ_SYM_LENGTH] + 1;
        i = i + 1;
    }

    i = 0;
    while (i < reloc_count) {
        record = relocs + i * OBJ_REL_FIELDS;
        kind = record[OBJ_REL_KIND];
        offset = record[OBJ_REL_OFFSET];
        addend = record[OBJ_REL_ADDEND];
        symbol = record[OBJ_REL_SYMBOL];
        symbol = symbol < 0 ? -symbol : symbol + 4;
        if (kind == OBJ_CALL26) {
            object_reloc(image + reloc_at, offset, ELF_CALL26, symbol, addend);
        } else {
            object_reloc(image + reloc_at, offset, ELF_MOVW_G0_NC, symbol, addend);
            reloc_at = reloc_at + ELF_RELA;
            object_reloc(image + reloc_at, offset + 4, ELF_MOVW_G1, symbol, addend);
        }
        reloc_at = reloc_at + ELF_RELA;
        i = i + 1;
    }
    return size;
}

#endif
