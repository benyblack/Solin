/* Static AArch64 linker used by ld for kernel, user SDK and assembly objects.
   The target layout is shared with the bootstrap kernel and user linker scripts. */
#include "api.h"
#include <elf.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { MAX_OBJECTS = 40, MAX_SECTIONS = 256, MAX_GLOBALS = 4096, MAX_GOT = 512 };
enum { START_TEXT, TEXT, RODATA, DATA, BSS, DISCARD };
struct section {
    const Elf64_Shdr *header;
    uint64_t address;
    int group;
};
struct object {
    const char *path;
    unsigned char *file;
    size_t size;
    struct section *sections;
    unsigned count, symcount;
    Elf64_Sym *syms;
    const char *strings;
    size_t strsize;
};
struct definition { const char *name; struct object *obj; unsigned index; uint64_t absolute; };
static struct object objects[MAX_OBJECTS];
static struct definition globals[MAX_GLOBALS];
static unsigned nobj, nglobal, ngot;
static uint64_t got_values[MAX_GOT], got_base;
/* Keep some input data in the linker's static storage, leaving heap room for the output. */
static _Alignas(16) unsigned char input_storage[96 * 1024];
static size_t input_used;
static uint64_t rx, rw, text_end, data_end, bss_end, stack_top;
static size_t rw_offset, file_size;
static unsigned char *image;
static bool kernel, user_sdk;
static const char *context;

static bool fail(const char *msg)
{
    print("ld: ");
    if (context) { print(context); print(": "); }
    print(msg);
    print("\n");
    return false;
}
static bool range(uint64_t off, uint64_t len, uint64_t total)
{
    return off <= total && len <= total - off;
}
static uint64_t align_up(uint64_t n, uint64_t a) { return (n + a - 1) & ~(a - 1); }
static bool str_ok(const char *s, size_t n, size_t i)
{
    while (i < n) if (!s[i++]) return true;
    return false;
}
static bool prefix(const char *s, const char *p)
{
    while (*p && *p == *s) { ++p; ++s; }
    return !*p;
}

static void *input_alloc(size_t bytes)
{
    size_t start = align_up(input_used, 16);
    if (bytes > sizeof(input_storage) - start)
        return user_alloc(bytes);
    input_used = start + bytes;
    return input_storage + start;
}

static bool load(const char *path)
{
    context = path;
    struct solin_file_info st;
    if (nobj == MAX_OBJECTS || file_stat(path, &st, SOLIN_FILE_SELF) != 1 ||
        st.size < sizeof(Elf64_Ehdr) || st.size > 524288) return fail("invalid object size or path");
    struct object *o = &objects[nobj++];
    o->path = path;
    o->size = st.size;
    o->file = input_alloc(st.size);
    if (!o->file || file_read(path, o->file, st.size) != st.size) return fail("cannot read object");
    Elf64_Ehdr *e = (void *)o->file;
    if ((e->e_ident[0] != 127 || e->e_ident[1] != 'E' || e->e_ident[2] != 'L' || e->e_ident[3] != 'F') || e->e_ident[EI_CLASS] != ELFCLASS64 ||
        e->e_ident[EI_DATA] != ELFDATA2LSB || e->e_type != ET_REL || e->e_machine != EM_AARCH64 ||
        e->e_version != EV_CURRENT || e->e_ident[EI_VERSION] != EV_CURRENT ||
        (e->e_shoff & 7) || e->e_ehsize != sizeof(Elf64_Ehdr) || e->e_shentsize != sizeof(Elf64_Shdr) || !e->e_shnum || e->e_shnum > MAX_SECTIONS ||
        e->e_shstrndx >= e->e_shnum || !range(e->e_shoff, e->e_shnum * sizeof(Elf64_Shdr), o->size))
        return fail("invalid AArch64 relocatable ELF");
    Elf64_Shdr *table = (void *)(o->file + e->e_shoff);
    Elf64_Shdr *names = &table[e->e_shstrndx];
    if (names->sh_type != SHT_STRTAB || !range(names->sh_offset, names->sh_size, o->size))
        return fail("bad section string table");
    o->count = e->e_shnum;
    o->sections = input_alloc(o->count * sizeof(*o->sections));
    if (!o->sections) return fail("out of memory");
    unsigned symtab = 0;
    for (unsigned i = 0; i < o->count; ++i) {
        struct section *s = &o->sections[i];
        const Elf64_Shdr *h = &table[i];
        s->header = h;
        if ((h->sh_type != SHT_NOBITS && !range(h->sh_offset, h->sh_size, o->size)) ||
            !str_ok((char *)o->file + names->sh_offset, names->sh_size, h->sh_name))
            return fail("section outside object");
        const char *name = (char *)o->file + names->sh_offset + h->sh_name;
        s->group = DISCARD;
        if (h->sh_flags & SHF_ALLOC && !prefix(name, ".eh_frame") && !prefix(name, ".note")) {
            if (h->sh_size > 4194304 || h->sh_addralign > 65536 ||
                (h->sh_addralign & (h->sh_addralign - 1))) return fail("invalid section alignment or size");
            if (h->sh_type == SHT_NOBITS) s->group = BSS;
            else if (h->sh_type != SHT_PROGBITS) return fail("unsupported allocated section");
            else if (!strcmp(name, user_sdk ? ".text.start" : ".text.boot")) s->group = START_TEXT;
            else if (h->sh_flags & SHF_EXECINSTR) s->group = TEXT;
            else if (h->sh_flags & SHF_WRITE) s->group = DATA;
            else s->group = RODATA;
        }
        if (h->sh_type == SHT_SYMTAB) {
            if (symtab || (h->sh_offset & 7) || h->sh_link >= o->count || h->sh_entsize != sizeof(Elf64_Sym) ||
                h->sh_size % sizeof(Elf64_Sym)) return fail("invalid symbol table");
            symtab = i;
            Elf64_Shdr *str = &table[h->sh_link];
            if (str->sh_type != SHT_STRTAB || !range(str->sh_offset, str->sh_size, o->size))
                return fail("bad symbol string table");
            o->syms = (void *)(o->file + h->sh_offset);
            o->symcount = h->sh_size / sizeof(Elf64_Sym);
            o->strings = (char *)o->file + str->sh_offset;
            o->strsize = str->sh_size;
        }
    }
    if (!symtab) return fail("missing symbol table");
    for (unsigned i = 0; i < o->count; ++i) {
        Elf64_Shdr *h = &table[i];
        if (h->sh_type == SHT_RELA && ((h->sh_offset & 7) || h->sh_link != symtab || h->sh_info >= o->count ||
            h->sh_entsize != sizeof(Elf64_Rela) || h->sh_size % sizeof(Elf64_Rela)))
            return fail("invalid relocations");
        if (h->sh_type == SHT_REL) return fail("implicit addends are unsupported");
    }
    return true;
}
static struct definition *lookup(const char *name)
{
    for (unsigned i = 0; i < nglobal; ++i)
        if (!strcmp(name, globals[i].name)) return &globals[i];
    return 0;
}
static bool define(const char *name, struct object *o, unsigned idx, uint64_t addr)
{
    struct definition *old = lookup(name);
    if (old) {
        if (o && ELF64_ST_BIND(o->syms[idx].st_info) == STB_WEAK) return true;
        if (!old->obj || ELF64_ST_BIND(old->obj->syms[old->index].st_info) != STB_WEAK) {
            context = name; return fail("duplicate symbol");
        }
    } else {
        if (nglobal == MAX_GLOBALS) return fail("too many symbols");
        old = &globals[nglobal++];
    }
    *old = (struct definition){name, o, idx, addr};
    return true;
}
static bool collect(void)
{
    for (unsigned i = 0; i < nobj; ++i) {
        struct object *o = &objects[i];
        context = o->path;
        for (unsigned j = 1; j < o->symcount; ++j) {
            Elf64_Sym *s = &o->syms[j];
            if (!str_ok(o->strings, o->strsize, s->st_name)) return fail("bad symbol name");
            if (s->st_shndx != SHN_UNDEF && s->st_shndx < SHN_LORESERVE &&
                (s->st_shndx >= o->count || s->st_value > o->sections[s->st_shndx].header->sh_size))
                return fail("bad symbol offset");
            if (s->st_shndx == SHN_COMMON) return fail("compile objects with -fno-common");
            if (s->st_shndx != SHN_UNDEF && ELF64_ST_BIND(s->st_info) != STB_LOCAL &&
                !define(o->strings + s->st_name, o, j, 0)) return false;
        }
    }
    return true;
}
static bool address(struct object *o, unsigned i, uint64_t *v)
{
    if (i >= o->symcount) return fail("bad relocation symbol");
    Elf64_Sym *s = &o->syms[i];
    if (!i) { *v = 0; return true; }
    if (s->st_shndx == SHN_UNDEF || ELF64_ST_BIND(s->st_info) == STB_WEAK) {
        const char *name = o->strings + s->st_name;
        struct definition *d = lookup(name);
        if (!d) {
            if (ELF64_ST_BIND(s->st_info) == STB_WEAK) { *v = 0; return true; }
            context = name; return fail("undefined symbol");
        }
        if (!d->obj) { *v = d->absolute; return true; }
        o = d->obj;
        s = &o->syms[d->index];
    }
    if (s->st_shndx == SHN_ABS) { *v = s->st_value; return true; }
    if (s->st_shndx >= o->count || o->sections[s->st_shndx].group == DISCARD)
        return fail("symbol in discarded section");
    *v = o->sections[s->st_shndx].address + s->st_value;
    return true;
}
static uint64_t place(int group, uint64_t cursor)
{
    for (unsigned i = 0; i < nobj; ++i) for (unsigned j = 0; j < objects[i].count; ++j) {
        struct section *s = &objects[i].sections[j];
        if (s->group != group) continue;
        cursor = align_up(cursor, s->header->sh_addralign ? s->header->sh_addralign : 1);
        s->address = cursor;
        cursor += s->header->sh_size;
    }
    return cursor;
}
static bool got_slot(uint64_t value, uint64_t *addr)
{
    unsigned i = 0;
    while (i < ngot && got_values[i] != value) ++i;
    if (i == MAX_GOT) return fail("global offset table full");
    if (i == ngot) got_values[ngot++] = value;
    *addr = got_base + 8 * i;
    return true;
}
static bool relocate(unsigned char *p, unsigned kind, uint64_t val, uint64_t pc)
{
    uint32_t word;
    if (kind == R_AARCH64_ABS64) { memcpy(p, &val, 8); return true; }
    memcpy(&word, p, 4);
    int64_t delta = (int64_t)(val - pc);
    unsigned shift;
    switch (kind) {
    case R_AARCH64_ABS32:
        if (val > UINT32_MAX) return fail("32-bit relocation overflow");
        word = val; break;
    case R_AARCH64_PREL32:
        if (delta < INT32_MIN || delta > INT32_MAX) return fail("relative relocation overflow");
        word = delta; break;
    case R_AARCH64_CONDBR19: case R_AARCH64_LD_PREL_LO19:
        if ((delta & 3) || delta < -(1L<<20) || delta >= (1L<<20)) return fail("19-bit reference out of range");
        word = (word & ~(0x7ffffU << 5)) | (((delta >> 2) & 0x7ffff) << 5); break;
    case R_AARCH64_CALL26: case R_AARCH64_JUMP26:
        if ((delta & 3) || delta < -(1L<<27) || delta >= (1L<<27)) return fail("branch out of range");
        word = (word & 0xfc000000) | ((delta >> 2) & 0x3ffffff); break;
    case R_AARCH64_MOVW_UABS_G0_NC: case R_AARCH64_MOVW_UABS_G1:
        shift = kind == R_AARCH64_MOVW_UABS_G1 ? 16 : 0;
        word = (word & ~(0xffffU << 5)) | (((val >> shift) & 0xffff) << 5); break;
    case R_AARCH64_ADR_GOT_PAGE:
        if (!got_slot(val, &val)) return false;
        /* fall through */
    case R_AARCH64_ADR_PREL_PG_HI21:
        delta = (int64_t)((val & ~4095UL) - (pc & ~4095UL)) >> 12;
        if (delta < -(1L<<20) || delta >= (1L<<20)) return fail("ADRP out of range");
        word = (word & 0x9f00001f) | (((uint32_t)delta & 3U) << 29) | (((delta >> 2) & 0x7ffff) << 5);
        break;
    case R_AARCH64_LD64_GOT_LO12_NC:
        if (!got_slot(val, &val)) return false;
        /* fall through */
    case R_AARCH64_LDST64_ABS_LO12_NC: shift = 3; goto lo12;
    case R_AARCH64_LDST32_ABS_LO12_NC: shift = 2; goto lo12;
    case R_AARCH64_LDST16_ABS_LO12_NC: shift = 1; goto lo12;
    case R_AARCH64_LDST128_ABS_LO12_NC: shift = 4; goto lo12;
    case R_AARCH64_ADD_ABS_LO12_NC: case R_AARCH64_LDST8_ABS_LO12_NC:
        shift = 0;
    lo12:
        if (val & ((1U << shift) - 1)) return fail("unaligned low address");
        word = (word & ~(4095U << 10)) | (((val & 4095) >> shift) << 10); break;
    default: return fail("unsupported AArch64 relocation");
    }
    memcpy(p, &word, 4);
    return true;
}
static size_t file_offset(uint64_t addr) { return addr >= rw ? rw_offset + addr - rw : 4096 + addr - rx; }
static bool emit(void)
{
    for (unsigned i = 0; i < nobj; ++i) {
        struct object *o = &objects[i];
        context = o->path;
        for (unsigned j = 0; j < o->count; ++j) {
            struct section *s = &o->sections[j];
            if (s->group < BSS)
                memcpy(image + file_offset(s->address), o->file + s->header->sh_offset, s->header->sh_size);
        }
        for (unsigned j = 0; j < o->count; ++j) {
            const Elf64_Shdr *h = o->sections[j].header;
            if (h->sh_type != SHT_RELA) continue;
            struct section *s = &o->sections[h->sh_info];
            if (s->group == DISCARD) continue;
            Elf64_Rela *rels = (void *)(o->file + h->sh_offset);
            for (size_t k = 0; k < h->sh_size / sizeof(*rels); ++k) {
                unsigned kind = ELF64_R_TYPE(rels[k].r_info);
                uint64_t off = rels[k].r_offset, v;
                if (kind == R_AARCH64_NONE) continue;
                if (s->group == BSS || !range(off, kind == R_AARCH64_ABS64 ? 8 : 4, s->header->sh_size))
                    return fail("relocation outside section");
                if (!address(o, ELF64_R_SYM(rels[k].r_info), &v) ||
                    !relocate(image + file_offset(s->address) + off, kind, v + rels[k].r_addend,
                              s->address + off)) return false;
            }
        }
    }
    return true;
}
static bool link_output(const char *out)
{
    rx = kernel ? 0x40080000 : SOLIN_USER_TEXT;
    rw = kernel ? 0x40400000 : SOLIN_USER_DATA;
    bool generated_start = !kernel && !user_sdk;
    uint64_t pos = place(TEXT, place(START_TEXT, rx + (generated_start ? 16 : 0)));
    text_end = generated_start ? pos : place(RODATA, pos);
    pos = place(DATA, generated_start ? place(RODATA, rw) : rw);
    got_base = align_up(pos, 8);
    /* Reserve the maximum number of slots actually referenced by input relocations. */
    unsigned slots = 0;
    for (unsigned i = 0; i < nobj; ++i) for (unsigned j = 0; j < objects[i].count; ++j) {
        const Elf64_Shdr *h = objects[i].sections[j].header;
        if (h->sh_type != SHT_RELA || objects[i].sections[h->sh_info].group == DISCARD) continue;
        Elf64_Rela *r = (void *)(objects[i].file + h->sh_offset);
        for (size_t k = 0; k < h->sh_size / sizeof(*r); ++k)
            if (ELF64_R_TYPE(r[k].r_info) == R_AARCH64_ADR_GOT_PAGE ||
                ELF64_R_TYPE(r[k].r_info) == R_AARCH64_LD64_GOT_LO12_NC) ++slots;
    }
    if (slots > MAX_GOT) slots = MAX_GOT;
    data_end = slots ? got_base + 8 * slots : pos;
    uint64_t bss_start = align_up(data_end, kernel ? 4096 : 8);
    bss_end = align_up(place(BSS, bss_start), 16);
    stack_top = bss_end + (kernel ? 16384 : 0);
    if (text_end - rx > (kernel ? 1536 * 1024 : SOLIN_TEXT_SIZE) ||
        stack_top - rw > (kernel ? 4 * 1024 * 1024 : SOLIN_DATA_SIZE)) return fail("image exceeds target memory");
    if (kernel && (!define("__bss_start", 0, 0, bss_start) || !define("__bss_end", 0, 0, bss_end) ||
        !define("__stack_top", 0, 0, stack_top) || !define("__kernel_code_end", 0, 0, text_end) ||
        !define("__kernel_data_base", 0, 0, rw))) return false;
    struct definition *entry = lookup(generated_start ? "main" : "_start");
    uint64_t start;
    if (!entry || !entry->obj) return fail("missing entry point");
    if (!address(entry->obj, entry->index, &start)) return false;
    if (start < rx || start >= text_end || (start & 3)) return fail("entry outside code");
    rw_offset = align_up(4096 + text_end - rx, 4096);
    file_size = rw_offset + data_end - rw;
    image = user_alloc(file_size);
    if (!image) return fail("out of memory allocating output");
    memset(image, 0, file_size);
    Elf64_Ehdr *e = (void *)image;
    memcpy(e->e_ident, "\177ELF\2\1\1", 7);
    e->e_type = ET_EXEC; e->e_machine = EM_AARCH64; e->e_version = EV_CURRENT;
    e->e_ehsize = sizeof(*e); e->e_phoff = sizeof(*e); e->e_phnum = 2; e->e_phentsize = sizeof(Elf64_Phdr);
    e->e_entry = generated_start ? rx : start;
    Elf64_Phdr *ph = (void *)(image + sizeof(*e));
    ph[0] = (Elf64_Phdr){PT_LOAD, PF_R|PF_X, 4096, rx, rx, text_end-rx, text_end-rx, 4096};
    ph[1] = (Elf64_Phdr){PT_LOAD, PF_R|PF_W, rw_offset, rw, rw, data_end-rw, stack_top-rw, 4096};
    if (generated_start) {
        uint32_t startup[] = {0x94000000U | ((start-rx)/4), 0xd2800008U | (SOLIN_SYS_EXIT << 5),
                              0xd4000001, 0xd4200000};
        memcpy(image + 4096, startup, sizeof(startup));
    }
    if (!emit()) return false;
    if (ngot) memcpy(image + file_offset(got_base), got_values, ngot * sizeof(*got_values));
    context = out;
    return file_write(out, image, file_size, !kernel) == (long)file_size || fail("cannot write image");
}
int main(int argc, char **argv)
{
    kernel = argc > 1 && !strcmp(argv[1], "-k");
    user_sdk = argc > 1 && !strcmp(argv[1], "-u");
    int first = kernel || user_sdk ? 3 : 2;
    if (argc <= first) { fail("usage: ld [-k|-u] OUTPUT OBJECT..."); return 1; }
    for (int i = first; i < argc; ++i) {
        if (argv[i][0] != '@') { if (!load(argv[i])) return 1; continue; }
        static char list[4096];
        long bytes = file_read(argv[i] + 1, list, sizeof(list)-1);
        if (argc != first + 1 || bytes < 1) { fail("invalid object list"); return 1; }
        list[bytes] = 0;
        char *p = list;
        while (*p) {
            while (*p && *p <= ' ') ++p;
            if (!*p) break;
            char *path = p;
            while (*p > ' ') ++p;
            if (*p) *p++ = 0;
            if (!load(path)) return 1;
        }
    }
    return collect() && link_output(argv[first-1]) ? 0 : 1;
}
