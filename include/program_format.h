#ifndef SOLIN_PROGRAM_FORMAT_H
#define SOLIN_PROGRAM_FORMAT_H

#include "process_abi.h"
#include <elf.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SOLIN_PROGRAM_WINDOW_SIZE 0x200000ul
#define SOLIN_LINUX_GNU_BASE 0x400000ul
#define SOLIN_LINUX_LLD_BASE 0x200000ul
#define SOLIN_LINUX_PIE_BASE SOLIN_LINUX_GNU_BASE
#define SOLIN_LINUX_IMAGE_LIMIT (2ul * SOLIN_PROGRAM_WINDOW_SIZE)

enum program_abi { PROGRAM_SOLIN, PROGRAM_LINUX };
enum { PROGRAM_HEADERS_MAX = 16, PROGRAM_SEGMENTS_MAX = 8, PROGRAM_INTERPRETER_MAX = 192 };

struct program_segment {
    const uint8_t *data;
    size_t file_size, memory_size;
    uintptr_t address;
    unsigned flags;
};

struct program {
    struct program_segment segments[PROGRAM_SEGMENTS_MAX];
    uintptr_t base, entry, phdr, image_end;
    const char *interpreter;
    unsigned segment_count, phnum;
    enum program_abi abi;
    bool legacy_stack;
};

static inline Elf64_Phdr program_header(const uint8_t *image, const Elf64_Ehdr *elf, unsigned i)
{
    Elf64_Phdr segment;
    memcpy(&segment, image + elf->e_phoff + i * sizeof(segment), sizeof(segment));
    return segment;
}

static inline bool program_file_range(const Elf64_Phdr *segment, size_t size)
{
    return segment->p_offset <= size && segment->p_filesz <= size - segment->p_offset;
}

static inline void program_add_segment(struct program *program, const uint8_t *image,
                                       const Elf64_Phdr *segment)
{
    program->segments[program->segment_count++] = (struct program_segment){
        image + segment->p_offset, segment->p_filesz, segment->p_memsz,
        segment->p_vaddr, segment->p_flags
    };
}

static inline bool program_entry_in(const Elf64_Ehdr *elf, const Elf64_Phdr *segment)
{
    return (segment->p_flags & PF_X) && segment->p_filesz >= 4 &&
           elf->e_entry >= segment->p_vaddr && elf->e_entry - segment->p_vaddr <= segment->p_filesz - 4;
}

/* The original one-segment executables also use the same text address. */
static inline bool program_parse_native(const uint8_t *image, size_t size,
                                        const Elf64_Ehdr *elf, struct program *program)
{
    if (elf->e_phnum > 2)
        return false;

    struct program parsed = {.base = SOLIN_USER_TEXT, .entry = elf->e_entry, .abi = PROGRAM_SOLIN};
    bool has_text = false, has_data = false;
    for (unsigned i = 0; i < elf->e_phnum; ++i) {
        Elf64_Phdr segment = program_header(image, elf, i);
        if (segment.p_type != PT_LOAD || segment.p_filesz > segment.p_memsz ||
            !program_file_range(&segment, size))
            return false;

        if (segment.p_flags == (PF_R | PF_X)) {
            if (has_text || segment.p_vaddr != SOLIN_USER_TEXT || segment.p_memsz > SOLIN_TEXT_SIZE ||
                !program_entry_in(elf, &segment))
                return false;
            has_text = true;
            parsed.legacy_stack = elf->e_phnum == 1 && segment.p_memsz <= SOLIN_PAGE_SIZE;
        } else if (segment.p_flags == (PF_R | PF_W)) {
            if (has_data || (segment.p_memsz && segment.p_vaddr != SOLIN_USER_DATA) ||
                segment.p_memsz > SOLIN_DATA_SIZE)
                return false;
            has_data = true;
        } else {
            return false;
        }
        program_add_segment(&parsed, image, &segment);
    }

    if (!has_text)
        return false;
    *program = parsed;
    return true;
}

static inline uintptr_t program_page_start(uintptr_t address)
{
    return address & ~(SOLIN_PAGE_SIZE - 1ul);
}

static inline uintptr_t program_page_end(uintptr_t address)
{
    return program_page_start(address + SOLIN_PAGE_SIZE - 1ul);
}

static inline bool program_load_range(const Elf64_Phdr *segment, const struct program *program)
{
    uintptr_t address = segment->p_vaddr;
    size_t align = segment->p_align;
    if (address < program->base || address - program->base >= SOLIN_LINUX_IMAGE_LIMIT ||
        !segment->p_memsz || segment->p_memsz > SOLIN_LINUX_IMAGE_LIMIT - (address - program->base) ||
        segment->p_filesz > segment->p_memsz ||
        (segment->p_flags != PF_R && segment->p_flags != (PF_R | PF_X) &&
         segment->p_flags != (PF_R | PF_W)) ||
        ((address ^ segment->p_offset) & (SOLIN_PAGE_SIZE - 1ul)) ||
        (align > 1 && ((align & (align - 1)) || ((address ^ segment->p_offset) & (align - 1)))))
        return false;

    uintptr_t start = program_page_start(address);
    uintptr_t end = program_page_end(address + segment->p_memsz);
    for (unsigned i = 0; i < program->segment_count; ++i) {
        const struct program_segment *other = &program->segments[i];
        if (start < program_page_end(other->address + other->memory_size) &&
            program_page_start(other->address) < end)
            return false;
    }
    return true;
}

static inline bool program_parse_linux(const uint8_t *image, size_t size, const Elf64_Ehdr *elf,
                                       uintptr_t pie_base, bool interpreter, struct program *program)
{
    /* ELF values also needed when building with the freestanding SDK. */
    enum { OSABI = 7, OSABI_SYSV = 0, OSABI_LINUX = 3,
           TYPE_NULL = 0, TYPE_DYNAMIC = 2, TYPE_INTERP = 3, TYPE_NOTE = 4, TYPE_PHDR = 6,
           TYPE_TLS = 7, TYPE_GNU_EH_FRAME = 0x6474e550, TYPE_GNU_STACK = 0x6474e551,
           TYPE_GNU_RELRO = 0x6474e552, TYPE_GNU_PROPERTY = 0x6474e553 };
    if ((elf->e_ident[OSABI] != OSABI_SYSV && elf->e_ident[OSABI] != OSABI_LINUX) || elf->e_flags)
        return false;
    if (interpreter && elf->e_type != ET_DYN)
        return false;
    uintptr_t bias = elf->e_type == ET_DYN ? pie_base : 0;
    uintptr_t base = bias ? bias : elf->e_entry & ~(SOLIN_PROGRAM_WINDOW_SIZE - 1ul);
    if (!bias && base != SOLIN_LINUX_GNU_BASE && base != SOLIN_LINUX_LLD_BASE)
        return false;
    if (bias && elf->e_entry >= SOLIN_LINUX_IMAGE_LIMIT)
        return false;

    struct program parsed = {.base = base, .entry = bias + elf->e_entry, .abi = PROGRAM_LINUX,
                             .phnum = elf->e_phnum};
    size_t phdr_size = elf->e_phnum * sizeof(Elf64_Phdr);
    uintptr_t declared_phdr = 0;
    bool has_entry = false, has_stack = false, has_phdr = false, has_dynamic = false;
    for (unsigned i = 0; i < elf->e_phnum; ++i) {
        Elf64_Phdr segment = program_header(image, elf, i);
        if (segment.p_type == TYPE_NULL)
            continue;
        if (!program_file_range(&segment, size))
            return false;

        switch (segment.p_type) {
        case PT_LOAD:
            has_entry |= program_entry_in(elf, &segment);
            if (bias && (segment.p_vaddr >= SOLIN_LINUX_IMAGE_LIMIT ||
                         (segment.p_align > 1 && (bias & (segment.p_align - 1)))))
                return false;
            segment.p_vaddr += bias;
            if (parsed.segment_count == PROGRAM_SEGMENTS_MAX || !program_load_range(&segment, &parsed))
                return false;
            program_add_segment(&parsed, image, &segment);
            uintptr_t end = program_page_end(segment.p_vaddr + segment.p_memsz);
            if (end > parsed.image_end)
                parsed.image_end = end;
            if (elf->e_phoff >= segment.p_offset && phdr_size <= segment.p_filesz &&
                elf->e_phoff - segment.p_offset <= segment.p_filesz - phdr_size)
                parsed.phdr = segment.p_vaddr + (elf->e_phoff - segment.p_offset);
            break;
        case TYPE_PHDR:
            if (has_phdr || segment.p_offset != elf->e_phoff || segment.p_filesz != phdr_size ||
                segment.p_memsz != phdr_size || (bias && segment.p_vaddr >= SOLIN_LINUX_IMAGE_LIMIT))
                return false;
            has_phdr = true;
            declared_phdr = segment.p_vaddr + bias;
            break;
        case TYPE_INTERP: {
            if (interpreter || parsed.interpreter || segment.p_filesz < 2 ||
                segment.p_filesz > PROGRAM_INTERPRETER_MAX)
                return false;
            const char *path = (const char *)image + segment.p_offset;
            if (path[0] != '/' || path[segment.p_filesz - 1])
                return false;
            for (size_t j = 1; j + 1 < segment.p_filesz; ++j) {
                if (!path[j])
                    return false;
            }
            parsed.interpreter = path;
            break;
        }
        case TYPE_DYNAMIC:
            if (has_dynamic || !segment.p_filesz || segment.p_filesz > segment.p_memsz)
                return false;
            has_dynamic = true;
            break;
        case TYPE_GNU_STACK:
            /* Linkers can use p_memsz to suggest a stack size. */
            if (has_stack || (segment.p_flags & ~(PF_R | PF_W)) || segment.p_filesz)
                return false;
            has_stack = true;
            break;
        case TYPE_NOTE:
        case TYPE_TLS:
        case TYPE_GNU_EH_FRAME:
        case TYPE_GNU_RELRO:
        case TYPE_GNU_PROPERTY:
            break;
        default:
            return false;
        }
    }

    if (!has_entry || (has_phdr && (!parsed.phdr || declared_phdr != parsed.phdr)) ||
        (has_dynamic != (interpreter || parsed.interpreter != NULL)) ||
        (bias && !has_dynamic) || (has_dynamic && !parsed.phdr))
        return false;
    *program = parsed;
    return true;
}

static inline bool program_elf_header(const uint8_t *image, size_t size, Elf64_Ehdr *elf)
{
    if (size < sizeof(*elf))
        return false;
    memcpy(elf, image, sizeof(*elf));
    const unsigned char *id = elf->e_ident;
    if (id[0] != 0x7f || id[1] != 'E' || id[2] != 'L' || id[3] != 'F' ||
        id[EI_CLASS] != ELFCLASS64 || id[EI_DATA] != ELFDATA2LSB ||
        id[EI_VERSION] != EV_CURRENT || elf->e_version != EV_CURRENT ||
        (elf->e_type != ET_EXEC && elf->e_type != ET_DYN) ||
        elf->e_machine != EM_AARCH64 || (elf->e_entry & 3) ||
        elf->e_ehsize != sizeof(*elf) || elf->e_phentsize != sizeof(Elf64_Phdr) ||
        elf->e_phnum == 0 || elf->e_phnum > PROGRAM_HEADERS_MAX || elf->e_phoff > size ||
        elf->e_phnum * sizeof(Elf64_Phdr) > size - elf->e_phoff)
        return false;
    return true;
}

static inline bool solin_program_parse_at(const uint8_t *image, size_t size, uintptr_t pie_base,
                                         struct program *program)
{
    Elf64_Ehdr elf;
    return program_elf_header(image, size, &elf) &&
           ((elf.e_type == ET_EXEC && program_parse_native(image, size, &elf, program)) ||
            program_parse_linux(image, size, &elf, pie_base, false, program));
}

static inline bool solin_program_parse(const uint8_t *image, size_t size, struct program *program)
{
    return solin_program_parse_at(image, size, SOLIN_LINUX_PIE_BASE, program);
}

#endif
