#ifndef SOLIN_CC_ELF_H
#define SOLIN_CC_ELF_H

/* ELF64 little-endian records shared by the compiler and linker. */
enum {
    ELF_HEADER = 64, ELF_PROGRAM = 56, ELF_SECTION = 64,
    ELF_SYMBOL = 24, ELF_RELA = 24,
    ELF_MACHINE = 183, ELF_REL = 1, ELF_EXEC = 2,
    ELF_TEXT_ADDR = 0x40200000, ELF_DATA_ADDR = 0x40240000,
    ELF_SEGMENT_LIMIT = 262144, ELF_FILE_LIMIT = 524288,
    ELF_MOVW_G0_NC = 264, ELF_MOVW_G1 = 265, ELF_CALL26 = 283,
    OBJ_UNDEFINED = 0, OBJ_TEXT, OBJ_RODATA, OBJ_BSS,
    OBJ_RELA, OBJ_SYMTAB, OBJ_STRTAB, OBJ_SHSTRTAB, OBJ_SECTIONS,
    OBJ_SYM_NAME = 0, OBJ_SYM_LENGTH, OBJ_SYM_SECTION, OBJ_SYM_VALUE,
    OBJ_SYM_ARITY, OBJ_SYM_FIELDS,
    OBJ_REL_OFFSET = 0, OBJ_REL_KIND, OBJ_REL_SYMBOL, OBJ_REL_ADDEND, OBJ_REL_FIELDS,
    OBJ_CALL26 = 1, OBJ_ADDRESS32
};

static long elf_align(long value, long alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

static void elf_clear(char *dst, long bytes)
{
    long i;
    i = 0;
    while (i < bytes) {
        dst[i] = 0;
        i = i + 1;
    }
}

static void elf_copy(char *dst, const char *src, long bytes)
{
    long i;
    i = 0;
    while (i < bytes) {
        dst[i] = src[i];
        i = i + 1;
    }
}

static void elf_put(char *dst, long value, long bytes)
{
    long byte;
    while (bytes) {
        byte = value % 256;
        if (byte < 0)
            byte = byte + 256;
        *dst = (char)byte;
        dst = dst + 1;
        value = (value - byte) / 256;
        bytes = bytes - 1;
    }
}

static void elf_header(char *image, long type)
{
    image[0] = 127;
    image[1] = 'E';
    image[2] = 'L';
    image[3] = 'F';
    image[4] = 2;
    image[5] = 1;
    image[6] = 1;
    elf_put(image + 16, type, 2);
    elf_put(image + 18, ELF_MACHINE, 2);
    elf_put(image + 20, 1, 4);
    elf_put(image + 52, ELF_HEADER, 2);
}

#endif
