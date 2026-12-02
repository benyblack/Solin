#ifndef SOLIN_CC_LINK_H
#define SOLIN_CC_LINK_H

#include "cc_exec.h"

enum {
    LINK_IMAGE = 0, LINK_TEXT_FILE, LINK_TEXT_SIZE, LINK_RODATA_FILE, LINK_RODATA_SIZE,
    LINK_BSS_SIZE, LINK_RELA_FILE, LINK_RELA_SIZE, LINK_SYMBOL_FILE, LINK_SYMBOL_SIZE,
    LINK_STRINGS_FILE, LINK_STRINGS_SIZE, LINK_FIRST_GLOBAL,
    LINK_TEXT_OFFSET, LINK_RODATA_OFFSET, LINK_BSS_OFFSET, LINK_FIELDS,
    LINK_INPUT_LIMIT = 14, LINK_SYMBOL_LIMIT = 4096
};

static long link_fail(const char *message)
{
    long length;
    length = 0;
    while (message[length])
        length = length + 1;
    console_write("link: ", 6);
    console_write(message, length);
    console_write("\n", 1);
    return -1;
}

/* Read one to four bytes as an unsigned integer. */
static long elf_get(const char *src, long bytes)
{
    long value;
    value = 0;
    while (bytes) {
        bytes = bytes - 1;
        value = value * 256 + (unsigned char)src[bytes];
    }
    return value;
}

static long link_field(const char *header)
{
    if (elf_get(header + 4, 4))
        return -1;
    return elf_get(header, 4);
}

static long link_range(long offset, long bytes, long size)
{
    return offset >= 0 && bytes >= 0 && offset <= size && bytes <= size - offset;
}

static long link_pos(const char *sections, long section)
{
    return link_field(sections + section * ELF_SECTION + 24);
}

static long link_size(const char *sections, long section)
{
    return link_field(sections + section * ELF_SECTION + 32);
}

static long link_name_valid(const char *name, long capacity)
{
    long i;
    if (capacity <= 0 || !name[0])
        return 0;
    i = 1;
    while (i < capacity && name[i])
        i = i + 1;
    return i < capacity;
}

static long link_prepare(long *object, const char *image, long size)
{
    long off;
    long i;
    long binding;
    long index;
    long value;
    long section;
    long name;
    long section_size;
    const char *sections;
    const char *symbol;
    const char *strings;
    if (size < ELF_HEADER || image[0] != 127 || image[1] != 'E' ||
        image[2] != 'L' || image[3] != 'F' || image[4] != 2 || image[5] != 1 ||
        image[6] != 1 || elf_get(image + 16, 2) != ELF_REL ||
        elf_get(image + 18, 2) != ELF_MACHINE || elf_get(image + 20, 4) != 1 ||
        elf_get(image + 52, 2) != ELF_HEADER || elf_get(image + 58, 2) != ELF_SECTION ||
        elf_get(image + 60, 2) != OBJ_SECTIONS || elf_get(image + 62, 2) != OBJ_SHSTRTAB)
        return link_fail("invalid Solin AArch64 object header");
    off = link_field(image + 40);
    if (off < ELF_HEADER || !link_range(off, OBJ_SECTIONS * ELF_SECTION, size))
        return link_fail("invalid object section table");
    sections = image + off;
    i = 1;
    while (i < OBJ_SECTIONS) {
        if (i != OBJ_BSS && !link_range(link_pos(sections, i), link_size(sections, i), size))
            return link_fail("object section outside input");
        i = i + 1;
    }

    object[LINK_IMAGE] = (long)image;
    object[LINK_TEXT_FILE] = link_pos(sections, OBJ_TEXT);
    object[LINK_TEXT_SIZE] = link_size(sections, OBJ_TEXT);
    object[LINK_RODATA_FILE] = link_pos(sections, OBJ_RODATA);
    object[LINK_RODATA_SIZE] = link_size(sections, OBJ_RODATA);
    object[LINK_BSS_SIZE] = link_size(sections, OBJ_BSS);
    object[LINK_RELA_FILE] = link_pos(sections, OBJ_RELA);
    object[LINK_RELA_SIZE] = link_size(sections, OBJ_RELA);
    object[LINK_SYMBOL_FILE] = link_pos(sections, OBJ_SYMTAB);
    object[LINK_SYMBOL_SIZE] = link_size(sections, OBJ_SYMTAB);
    object[LINK_STRINGS_FILE] = link_pos(sections, OBJ_STRTAB);
    object[LINK_STRINGS_SIZE] = link_size(sections, OBJ_STRTAB);
    object[LINK_FIRST_GLOBAL] = elf_get(sections + OBJ_SYMTAB * ELF_SECTION + 44, 4);
    if (elf_get(sections + OBJ_TEXT * ELF_SECTION + 4, 4) != 1 ||
        elf_get(sections + OBJ_RODATA * ELF_SECTION + 4, 4) != 1 ||
        elf_get(sections + OBJ_BSS * ELF_SECTION + 4, 4) != 8 ||
        elf_get(sections + OBJ_RELA * ELF_SECTION + 4, 4) != 4 ||
        elf_get(sections + OBJ_RELA * ELF_SECTION + 40, 4) != OBJ_SYMTAB ||
        elf_get(sections + OBJ_RELA * ELF_SECTION + 44, 4) != OBJ_TEXT ||
        link_field(sections + OBJ_RELA * ELF_SECTION + 56) != ELF_RELA ||
        elf_get(sections + OBJ_SYMTAB * ELF_SECTION + 4, 4) != 2 ||
        elf_get(sections + OBJ_SYMTAB * ELF_SECTION + 40, 4) != OBJ_STRTAB ||
        link_field(sections + OBJ_SYMTAB * ELF_SECTION + 56) != ELF_SYMBOL ||
        elf_get(sections + OBJ_STRTAB * ELF_SECTION + 4, 4) != 3 ||
        (object[LINK_TEXT_SIZE] % 4) || (object[LINK_BSS_SIZE] < 0) ||
        object[LINK_RELA_SIZE] % ELF_RELA || object[LINK_SYMBOL_SIZE] % ELF_SYMBOL ||
        object[LINK_FIRST_GLOBAL] < 1 ||
        object[LINK_FIRST_GLOBAL] > object[LINK_SYMBOL_SIZE] / ELF_SYMBOL)
        return link_fail("unsupported object section layout");

    strings = image + object[LINK_STRINGS_FILE];
    if (!object[LINK_STRINGS_SIZE] || strings[0])
        return link_fail("invalid object string table");
    index = 1;
    while (index < object[LINK_SYMBOL_SIZE] / ELF_SYMBOL) {
        symbol = image + object[LINK_SYMBOL_FILE] + index * ELF_SYMBOL;
        binding = (unsigned char)symbol[4];
        name = elf_get(symbol, 4);
        section = elf_get(symbol + 6, 2);
        value = link_field(symbol + 8);
        if (index < object[LINK_FIRST_GLOBAL]) {
            if (binding != 3 || name || section < OBJ_TEXT || section > OBJ_BSS || value)
                return link_fail("invalid local section symbol");
        } else {
            if ((binding != 17 && binding != 18) || name >= object[LINK_STRINGS_SIZE] ||
                !link_name_valid(strings + name, object[LINK_STRINGS_SIZE] - name) ||
                section > OBJ_BSS || (binding == 18 && section && section != OBJ_TEXT))
                return link_fail("invalid global symbol");
        }
        section_size = 0;
        if (section == OBJ_TEXT)
            section_size = object[LINK_TEXT_SIZE];
        if (section == OBJ_RODATA)
            section_size = object[LINK_RODATA_SIZE];
        if (section == OBJ_BSS)
            section_size = object[LINK_BSS_SIZE];
        if (value < 0 || value > section_size ||
            (section == OBJ_TEXT && binding == 18 && (value % 4 || value == section_size)))
            return link_fail("symbol outside its section");
        index = index + 1;
    }
    return 0;
}

static long link_same(const char *left, const char *right)
{
    while (*left && *left == *right) {
        left = left + 1;
        right = right + 1;
    }
    return *left == *right;
}

static const char *link_symbol_at(const long *object, long index)
{
    return (const char *)object[LINK_IMAGE] + object[LINK_SYMBOL_FILE] + index * ELF_SYMBOL;
}

static const char *link_symbol_name(const long *object, const char *symbol)
{
    return (const char *)object[LINK_IMAGE] + object[LINK_STRINGS_FILE] + elf_get(symbol, 4);
}

static long link_symbol_addr(const long *object, const char *symbol)
{
    long section;
    long base;
    section = elf_get(symbol + 6, 2);
    base = 0;
    if (section == OBJ_TEXT)
        base = ELF_TEXT_ADDR + object[LINK_TEXT_OFFSET];
    if (section == OBJ_RODATA)
        base = ELF_DATA_ADDR + object[LINK_RODATA_OFFSET];
    if (section == OBJ_BSS)
        base = ELF_DATA_ADDR + object[LINK_BSS_OFFSET];
    return base + link_field(symbol + 8);
}

/* Find a definition across all inputs. A negative result means ambiguity. */
static long link_global(const long *objects, long count, const char *name, long binding)
{
    const long *object;
    const char *symbol;
    long i;
    long index;
    long address;
    address = 0;
    i = 0;
    while (i < count) {
        object = objects + i * LINK_FIELDS;
        index = object[LINK_FIRST_GLOBAL];
        while (index < object[LINK_SYMBOL_SIZE] / ELF_SYMBOL) {
            symbol = link_symbol_at(object, index);
            if (elf_get(symbol + 6, 2) && link_same(name, link_symbol_name(object, symbol))) {
                if (address || (binding && binding != (unsigned char)symbol[4]))
                    return -1;
                address = link_symbol_addr(object, symbol);
            }
            index = index + 1;
        }
        i = i + 1;
    }
    return address;
}

static long link_exports(const long *objects, long count)
{
    const long *object;
    const char *symbol;
    long total;
    long i;
    long index;
    total = 0;
    i = 0;
    while (i < count) {
        object = objects + i * LINK_FIELDS;
        total = total + object[LINK_SYMBOL_SIZE] / ELF_SYMBOL;
        i = i + 1;
    }
    if (total > LINK_SYMBOL_LIMIT)
        return link_fail("too many object symbols");
    i = 0;
    while (i < count) {
        object = objects + i * LINK_FIELDS;
        index = object[LINK_FIRST_GLOBAL];
        while (index < object[LINK_SYMBOL_SIZE] / ELF_SYMBOL) {
            symbol = link_symbol_at(object, index);
            if (elf_get(symbol + 6, 2) &&
                link_global(objects, count, link_symbol_name(object, symbol), 0) < 0)
                return link_fail("duplicate symbol definition");
            index = index + 1;
        }
        i = i + 1;
    }
    return 0;
}

static long link_relocate(char *output, const long *objects, long count, const long *object, long text_size)
{
    const char *reloc;
    const char *symbol;
    char *location;
    long offset;
    long type;
    long index;
    long addend;
    long upper;
    long target;
    long place;
    long instruction;
    long i;
    i = 0;
    while (i < object[LINK_RELA_SIZE]) {
        reloc = (const char *)object[LINK_IMAGE] + object[LINK_RELA_FILE] + i;
        offset = link_field(reloc);
        type = elf_get(reloc + 8, 4);
        index = elf_get(reloc + 12, 4);
        addend = elf_get(reloc + 16, 4);
        upper = elf_get(reloc + 20, 4);
        if (addend >= 2147483647 + (long)1 && upper == 65535 + (long)65535 * 65536)
            addend = addend - 65536 * (long)65536;
        else if (upper || addend >= 2147483647 + (long)1)
            return link_fail("relocation addend exceeds 32 bits");

        if (offset < 0 || offset % 4 || !link_range(offset, 4, object[LINK_TEXT_SIZE]) ||
            index < 1 || index >= object[LINK_SYMBOL_SIZE] / ELF_SYMBOL)
            return link_fail("invalid relocation offset or symbol index");
        symbol = link_symbol_at(object, index);
        if (elf_get(symbol + 6, 2)) {
            target = link_symbol_addr(object, symbol);
        } else {
            target = link_global(objects, count, link_symbol_name(object, symbol),
                                 (unsigned char)symbol[4]);
            if (target <= 0)
                return link_fail("unresolved or incompatible symbol");
        }
        target = target + addend;
        place = object[LINK_TEXT_OFFSET] + offset;
        location = output + LINK_TEXT_FILE_START + place;
        instruction = elf_get(location, 4);
        if (type == ELF_CALL26) {
            if (instruction / 67108864 != 37 || target % 4 ||
                target < ELF_TEXT_ADDR + LINK_START_SIZE || target >= ELF_TEXT_ADDR + text_size)
                return link_fail("invalid branch relocation");
            target = (target - ELF_TEXT_ADDR - place) / 4;
            if (target < 0)
                target = target + 67108864;
            instruction = 37 * (long)67108864 + target;
        } else if (type == ELF_MOVW_G0_NC || type == ELF_MOVW_G1) {
            if (target < 0 || target >= (long)65536 * 65536)
                return link_fail("absolute relocation exceeds 32 bits");
            if (type == ELF_MOVW_G0_NC) {
                if (instruction / 2097152 != 1684)
                    return link_fail("invalid MOVZ relocation");
                target = target % 65536;
            } else {
                if (instruction / 2097152 != 1941)
                    return link_fail("invalid MOVK relocation");
                target = target / 65536;
            }
            instruction = instruction / 2097152 * 2097152 + target * 32 + instruction % 32;
        } else {
            return link_fail("unsupported AArch64 relocation");
        }
        elf_put(location, instruction, 4);
        i = i + ELF_RELA;
    }
    return 0;
}

static long link_image(long *objects, long count, char *output, long capacity)
{
    long *object;
    long i;
    long text;
    long rodata;
    long data;
    long bytes;
    long data_file;
    long main_address;
    const char *image;
    text = LINK_START_SIZE;
    rodata = 0;
    i = 0;
    while (i < count) {
        object = objects + i * LINK_FIELDS;
        object[LINK_TEXT_OFFSET] = text;
        object[LINK_RODATA_OFFSET] = rodata;
        text = text + object[LINK_TEXT_SIZE];
        rodata = rodata + object[LINK_RODATA_SIZE];
        rodata = elf_align(rodata, 8);
        i = i + 1;
    }
    data = rodata;
    i = 0;
    while (i < count) {
        object = objects + i * LINK_FIELDS;
        object[LINK_BSS_OFFSET] = data;
        data = data + object[LINK_BSS_SIZE];
        data = elf_align(data, 8);
        i = i + 1;
    }
    data_file = elf_align(LINK_TEXT_FILE_START + text, 8);
    bytes = link_exec_size(text, rodata);
    if (text > ELF_SEGMENT_LIMIT || data > ELF_SEGMENT_LIMIT || bytes > ELF_FILE_LIMIT ||
        (output && bytes > capacity))
        return link_fail("executable exceeds the available image space");
    if (!output)
        return bytes;
    if (link_exports(objects, count) < 0)
        return -1;
    main_address = link_global(objects, count, "main", 18);
    if (main_address <= 0)
        return link_fail("define one global main function");

    elf_clear(output, bytes);
    link_startup(output, text, rodata, data, main_address);
    i = 0;
    while (i < count) {
        object = objects + i * LINK_FIELDS;
        image = (const char *)object[LINK_IMAGE];
        elf_copy(output + LINK_TEXT_FILE_START + object[LINK_TEXT_OFFSET],
                 image + object[LINK_TEXT_FILE], object[LINK_TEXT_SIZE]);
        elf_copy(output + data_file + object[LINK_RODATA_OFFSET],
                 image + object[LINK_RODATA_FILE], object[LINK_RODATA_SIZE]);
        if (link_relocate(output, objects, count, object, text) < 0)
            return -1;
        i = i + 1;
    }
    return bytes;
}

#endif
