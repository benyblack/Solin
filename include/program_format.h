#ifndef SOLIN_PROGRAM_FORMAT_H
#define SOLIN_PROGRAM_FORMAT_H

#include "process_abi.h"
#include <elf.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct program_segment {
    const uint8_t *data;
    size_t file_size, memory_size;
};

struct program {
    struct program_segment text, data;
    uintptr_t entry;
    bool legacy_stack;
};

/* Copy only from checked file offsets to the kernel-chosen RX and RW regions.
   The original one-segment executables also use the same text address. */
static inline bool solin_program_parse(const uint8_t *image, size_t size, struct program *program)
{
    Elf64_Ehdr elf;
    if (size < sizeof(elf))
        return false;
    memcpy(&elf, image, sizeof(elf));
    const unsigned char *id = elf.e_ident;
    if (id[0] != 0x7f || id[1] != 'E' || id[2] != 'L' || id[3] != 'F' ||
        id[EI_CLASS] != ELFCLASS64 || id[EI_DATA] != ELFDATA2LSB ||
        id[EI_VERSION] != EV_CURRENT || elf.e_version != EV_CURRENT ||
        elf.e_type != ET_EXEC || elf.e_machine != EM_AARCH64 ||
        elf.e_ehsize != sizeof(elf) || elf.e_phentsize != sizeof(Elf64_Phdr) ||
        elf.e_phnum == 0 || elf.e_phnum > 2 || elf.e_phoff > size ||
        elf.e_phnum * sizeof(Elf64_Phdr) > size - elf.e_phoff)
        return false;

    struct program parsed = {.entry = elf.e_entry};
    bool has_data = false;
    for (unsigned i = 0; i < elf.e_phnum; ++i) {
        Elf64_Phdr segment;
        memcpy(&segment, image + elf.e_phoff + i * sizeof(segment), sizeof(segment));
        if (segment.p_type != PT_LOAD || segment.p_filesz > segment.p_memsz ||
            segment.p_offset > size || segment.p_filesz > size - segment.p_offset)
            return false;

        struct program_segment contents = {
            image + segment.p_offset, segment.p_filesz, segment.p_memsz
        };
        if (segment.p_flags == (PF_R | PF_X)) {
            if (parsed.text.data || segment.p_vaddr != SOLIN_USER_TEXT ||
                segment.p_memsz > SOLIN_TEXT_SIZE || segment.p_filesz < 4)
                return false;
            parsed.text = contents;
        } else if (segment.p_flags == (PF_R | PF_W)) {
            if (has_data || (segment.p_memsz && segment.p_vaddr != SOLIN_USER_DATA) ||
                segment.p_memsz > SOLIN_DATA_SIZE)
                return false;
            has_data = true;
            parsed.data = contents;
        } else {
            return false;
        }
    }

    if (!parsed.text.data || elf.e_entry < SOLIN_USER_TEXT || (elf.e_entry & 3) ||
        elf.e_entry - SOLIN_USER_TEXT > parsed.text.file_size - 4)
        return false;

    parsed.legacy_stack = elf.e_phnum == 1 && parsed.text.memory_size <= SOLIN_PAGE_SIZE;
    *program = parsed;
    return true;
}

#endif
