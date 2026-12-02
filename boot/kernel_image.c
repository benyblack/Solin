#include "kernel_image.h"
#include <elf.h>
#include <string.h>

/* Restrict loads to the linked kernel ranges, clear of the loader, scratch
   buffers, and the user address window. */
enum {
    CODE_START = 0x40080000, CODE_END = 0x40200000,
    DATA_START = 0x40400000, DATA_END = 0x40800000,
};

bool kernel_image_parse(const uint8_t *headers, size_t header_size, size_t file_size,
                        struct kernel_image *image)
{
    Elf64_Ehdr header;
    if (header_size < sizeof(header))
        return false;
    memcpy(&header, headers, sizeof(header));
    const unsigned char *id = header.e_ident;
    if (id[0] != 0x7f || id[1] != 'E' || id[2] != 'L' || id[3] != 'F' ||
        id[EI_CLASS] != ELFCLASS64 || id[EI_DATA] != ELFDATA2LSB ||
        id[EI_VERSION] != EV_CURRENT || header.e_version != EV_CURRENT ||
        header.e_type != ET_EXEC || header.e_machine != EM_AARCH64 ||
        header.e_ehsize != sizeof(header) || header.e_phentsize != sizeof(Elf64_Phdr) ||
        !header.e_phnum || header.e_phnum > 2 || header.e_phoff > header_size ||
        header.e_phnum * sizeof(Elf64_Phdr) > header_size - header.e_phoff)
        return false;

    struct kernel_image parsed = {.entry = header.e_entry};
    for (unsigned i = 0; i < header.e_phnum; ++i) {
        Elf64_Phdr segment;
        memcpy(&segment, headers + header.e_phoff + i * sizeof(segment), sizeof(segment));
        if (segment.p_type != PT_LOAD || segment.p_paddr != segment.p_vaddr ||
            segment.p_filesz > segment.p_memsz || segment.p_offset > file_size ||
            segment.p_filesz > file_size - segment.p_offset)
            return false;

        struct kernel_segment *destination;
        uintptr_t start, end;
        if (segment.p_flags == (PF_R | PF_X)) {
            destination = &parsed.code;
            start = CODE_START;
            end = CODE_END;
        } else if (segment.p_flags == (PF_R | PF_W)) {
            destination = &parsed.data;
            start = DATA_START;
            end = DATA_END;
            /* GNU ld can emit an empty writable segment with address zero. */
            if (!segment.p_memsz)
                continue;
        } else {
            return false;
        }
        if (destination->memory_size || segment.p_paddr < start || segment.p_paddr >= end ||
            segment.p_memsz > end - segment.p_paddr)
            return false;
        *destination = (struct kernel_segment){
            segment.p_paddr, segment.p_offset, segment.p_filesz, segment.p_memsz,
        };
    }

    if (parsed.code.file_size < 4 || (parsed.entry & 3) || parsed.entry < parsed.code.address ||
        parsed.entry - parsed.code.address > parsed.code.file_size - 4)
        return false;
    *image = parsed;
    return true;
}
