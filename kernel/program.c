#include "program.h"
#include "user_abi.h"
#include <elf.h>
#include <string.h>

/* Solin's linker produces a static ELF with one read-only executable segment.
   Section headers are optional. Never use a file-supplied address as a copy target. */
bool program_parse(const uint8_t *image, size_t size, struct program *program)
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
        elf.e_phnum != 1 || elf.e_phoff > size || size - elf.e_phoff < sizeof(Elf64_Phdr))
        return false;
    Elf64_Phdr segment;
    memcpy(&segment, image + elf.e_phoff, sizeof(segment));
    if (segment.p_type != PT_LOAD || segment.p_flags != (PF_R | PF_X) ||
        segment.p_vaddr != SOLIN_USER_TEXT || segment.p_filesz > segment.p_memsz ||
        segment.p_memsz > SOLIN_PAGE_SIZE || segment.p_offset > size ||
        segment.p_filesz > size - segment.p_offset || segment.p_filesz < 4 ||
        elf.e_entry < SOLIN_USER_TEXT || (elf.e_entry & 3) ||
        elf.e_entry - SOLIN_USER_TEXT > segment.p_filesz - 4)
        return false;
    *program = (struct program){image + segment.p_offset, segment.p_filesz, elf.e_entry};
    return true;
}
