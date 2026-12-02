/* A bounded AArch64 assembler for Solin's freestanding sources. */
#include "api.h"
#include "cc_elf_records.h"
#define SOLIN_ASSEMBLER_PREPROCESS
#include "cc_preprocess.h"

enum {
    SOURCE_LIMIT = 65536, LINE_LIMIT = 4096, LINE_LENGTH = 512,
    SECTION_LIMIT = 8, SECTION_BYTES = 65536, SYMBOL_LIMIT = 1024,
    FIXUP_LIMIT = 1024, LITERAL_LIMIT = 256, MACRO_LIMIT = 32,
    OPERAND_LIMIT = 8, NAME_LENGTH = 64, EXPANSION_LIMIT = 16,
    LINE_BUDGET = 32768,
    ABS64 = 257, ABS32 = 258, LD_PREL_LO19 = 273, CONDBR19 = 280,
    JUMP26 = 282, CALL26 = 283
};

struct section {
    char name[NAME_LENGTH];
    char *bytes;
    long size;
    long alignment;
    int type;
    int flags;
    int mapping;
    int relocation_section;
    long relocation_count;
    long offset;
    long name_offset;
};

struct symbol {
    char name[NAME_LENGTH];
    long value;
    long size;
    int section;
    int global;
    int type;
    int index;
};

struct expression {
    int symbol;
    long addend;
};

struct fixup {
    struct expression value;
    long offset;
    int section;
    int kind;
    int line;
};

struct literal {
    struct expression value;
    long offset;
    int section;
    int reg;
    int width;
    int line;
};

struct macro {
    char name[NAME_LENGTH];
    char params[OPERAND_LIMIT][NAME_LENGTH];
    int count;
    int start;
    int end;
};

struct assembler {
    char *source;
    char *lines[LINE_LIMIT];
    struct section sections[SECTION_LIMIT + 1];
    struct symbol symbols[SYMBOL_LIMIT + 1];
    struct fixup fixups[FIXUP_LIMIT];
    struct literal literals[LITERAL_LIMIT];
    struct macro macros[MACRO_LIMIT];
    int backward[10];
    int forward[10];
    int section_count;
    int symbol_count;
    int fixup_count;
    int literal_count;
    int macro_count;
    int current;
    int line;
    int budget;
    const char *path;
    const char *error;
};

struct register_operand {
    int number;
    int width;
    int stack;
};

static long length(const char *s)
{
    const char *end = s;
    while (*end)
        ++end;
    return end - s;
}

static int equal(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static int prefix(const char *s, const char *start)
{
    while (*start) {
        if (*s++ != *start++)
            return 0;
    }
    return 1;
}

static int space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static char *trim(char *s)
{
    while (space(*s))
        ++s;
    char *end = s + length(s);
    while (end > s && space(end[-1]))
        --end;
    *end = 0;
    return s;
}

static int name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '$';
}

static int digit(char c)
{
    return c >= '0' && c <= '9';
}

static int fail(struct assembler *as, const char *message)
{
    if (!as->error)
        as->error = message;
    return 0;
}

static int copy_name(struct assembler *as, char *out, const char *s)
{
    long n = length(s);
    if (!n || n >= NAME_LENGTH)
        return fail(as, "invalid or too long name");
    elf_copy(out, s, n + 1);
    return 1;
}

static int number(char **input, long *out)
{
    char *s = *input;
    unsigned long n = 0;
    unsigned long base = 10;
    int negative = 0;
    int count = 0;
    while (space(*s))
        ++s;
    if (*s == '+' || *s == '-') {
        negative = *s == '-';
        ++s;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        base = 16;
    }
    for (;;) {
        unsigned long value;
        if (digit(*s))
            value = (unsigned long)(*s - '0');
        else if (*s >= 'a' && *s <= 'f')
            value = (unsigned long)(*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'F')
            value = (unsigned long)(*s - 'A' + 10);
        else
            break;
        if (value >= base || n > (~0ul - value) / base)
            return 0;
        n = n * base + value;
        ++s;
        ++count;
    }
    if (!count)
        return 0;
    *out = (long)(negative ? 0ul - n : n);
    *input = s;
    return 1;
}

static int immediate(char *s, long *out)
{
    if (*s == '#')
        ++s;
    return number(&s, out) && !*trim(s);
}

static int new_symbol(struct assembler *as, const char *name)
{
    if (as->symbol_count == SYMBOL_LIMIT)
        return fail(as, "too many symbols");
    int id = ++as->symbol_count;
    if (name && !copy_name(as, as->symbols[id].name, name))
        return 0;
    return id;
}

static int mapped_symbol(struct assembler *as, const char *name)
{
    for (int i = 1; i <= as->symbol_count; ++i) {
        if (equal(as->symbols[i].name, name))
            return i;
    }
    return new_symbol(as, name);
}

static int parse_expression(struct assembler *as, char *s, struct expression *out)
{
    out->symbol = 0;
    out->addend = 0;
    if (immediate(s, &out->addend))
        return 1;
    char *end = s;
    while (name_char(*end))
        ++end;
    if (end == s)
        return fail(as, "invalid symbol expression");
    char tail = *end;
    *end = 0;
    if (end == s + 2 && digit(s[0]) && (s[1] == 'f' || s[1] == 'b')) {
        int *id = (s[1] == 'f' ? as->forward : as->backward) + s[0] - '0';
        if (!*id && s[1] == 'f')
            *id = new_symbol(as, 0);
        out->symbol = *id;
    } else if (equal(s, ".")) {
        out->symbol = new_symbol(as, 0);
        if (out->symbol) {
            as->symbols[out->symbol].section = as->current;
            as->symbols[out->symbol].value = as->sections[as->current].size;
        }
    } else if (!digit(*s)) {
        out->symbol = mapped_symbol(as, s);
    }
    *end = tail;
    if (!out->symbol)
        return fail(as, "unknown numeric label or invalid symbol");
    end = trim(end);
    if (*end && ((*end != '+' && *end != '-') || !immediate(end, &out->addend)))
        return fail(as, "invalid symbol addend");
    return 1;
}

static int define_label(struct assembler *as, char *name)
{
    int id;
    if (digit(name[0]) && !name[1]) {
        int n = name[0] - '0';
        id = as->forward[n];
        if (!id)
            id = new_symbol(as, 0);
        as->backward[n] = id;
        as->forward[n] = 0;
    } else if (digit(name[0])) {
        return fail(as, "numeric labels must be a single digit");
    } else {
        id = mapped_symbol(as, name);
    }
    if (!id)
        return 0;
    struct symbol *symbol = as->symbols + id;
    if (symbol->section)
        return fail(as, "label already defined");
    symbol->section = as->current;
    symbol->value = as->sections[as->current].size;
    return 1;
}

static int select_section(struct assembler *as, const char *name, int flags, int type)
{
    for (int i = 1; i <= as->section_count; ++i) {
        struct section *section = as->sections + i;
        if (equal(section->name, name)) {
            if (section->flags != flags || section->type != type)
                return fail(as, "conflicting section attributes");
            as->current = i;
            return 1;
        }
    }
    if (as->section_count == SECTION_LIMIT)
        return fail(as, "too many sections");
    as->current = ++as->section_count;
    struct section *section = as->sections + as->current;
    section->flags = flags;
    section->type = type;
    section->alignment = flags & 4 ? 4 : 1;
    return copy_name(as, section->name, name);
}

static int emit(struct assembler *as, long value, int bytes)
{
    struct section *section = as->sections + as->current;
    if (bytes > SECTION_BYTES - section->size)
        return fail(as, "section exceeds 64 KiB");
    if (section->type == 8) {
        if (value)
            return fail(as, "initialized value in a NOBITS section");
    } else {
        if (!section->bytes)
            section->bytes = user_alloc(SECTION_BYTES);
        if (!section->bytes)
            return fail(as, "out of memory");
        elf_put(section->bytes + section->size, value, bytes);
    }
    section->size += bytes;
    return 1;
}

static int mapping(struct assembler *as, int kind)
{
    struct section *section = as->sections + as->current;
    if (!(section->flags & 4) || section->mapping == kind)
        return 1;
    int id = new_symbol(as, kind == 1 ? "$x" : "$d");
    if (!id)
        return 0;
    as->symbols[id].section = as->current;
    as->symbols[id].value = section->size;
    section->mapping = kind;
    return 1;
}

static int instruction(struct assembler *as, unsigned word)
{
    struct section *section = as->sections + as->current;
    if (!(section->flags & 4) || section->size % 4)
        return fail(as, "instruction outside aligned code");
    return mapping(as, 1) && emit(as, word, 4);
}

static int align_section(struct assembler *as, long alignment)
{
    struct section *section = as->sections + as->current;
    if (alignment <= 0 || alignment > SECTION_BYTES || (alignment & (alignment - 1)))
        return fail(as, "alignment must be a power of two at most 64 KiB");
    if (section->alignment < alignment)
        section->alignment = alignment;
    long end = elf_align(section->size, alignment);
    while (section->size < end) {
        if (section->flags & 4 && section->mapping != 2 &&
            section->size % 4 == 0 && end - section->size >= 4) {
            if (!instruction(as, 0xd503201f))
                return 0;
        } else if (!emit(as, 0, 1)) {
            return 0;
        }
    }
    return 1;
}

static int link_at(struct assembler *as, int kind, struct expression value)
{
    if (as->fixup_count == FIXUP_LIMIT)
        return fail(as, "too many fixups");
    struct fixup *fixup = as->fixups + as->fixup_count++;
    fixup->kind = kind;
    fixup->value = value;
    fixup->section = as->current;
    fixup->offset = as->sections[as->current].size;
    fixup->line = as->line;
    return 1;
}

/* Split the top-level operands, keeping indexed addresses intact. */
static int operands(struct assembler *as, char *input, char **args, int capacity)
{
    if (!*input)
        return 0;
    int count = 0;
    int brackets = 0;
    int quote = 0;
    char *start = input;
    for (char *p = input;; ++p) {
        if (*p == '"')
            quote = !quote;
        if (!quote && *p == '[')
            ++brackets;
        if (!quote && *p == ']' && --brackets < 0) {
            fail(as, "unmatched bracket");
            return -1;
        }
        if (!*p || (*p == ',' && !brackets && !quote)) {
            if (count == capacity || (!*p && (quote || brackets))) {
                fail(as, "too many or unterminated operands");
                return -1;
            }
            int last = !*p;
            *p = 0;
            args[count] = trim(start);
            if (!*args[count++]) {
                fail(as, "empty operand");
                return -1;
            }
            if (last)
                return count;
            start = p + 1;
        }
    }
}

static int reg(char *s, struct register_operand *out)
{
    out->stack = 0;
    if (equal(s, "sp") || equal(s, "wsp")) {
        out->number = 31;
        out->width = *s == 's' ? 64 : 32;
        out->stack = 1;
        return 1;
    }
    if (*s != 'w' && *s != 'x')
        return 0;
    out->width = *s++ == 'w' ? 32 : 64;
    if (equal(s, "zr")) {
        out->number = 31;
        return 1;
    }
    long n;
    if (!digit(*s) || !number(&s, &n) || *s || n < 0 || n > 30)
        return 0;
    out->number = (int)n;
    return 1;
}

static int bits_fit(long value, int bits)
{
    long limit = 1l << (bits - 1);
    return value >= -limit && value < limit;
}

static int condition(const char *s)
{
    static const char *const names[] = {
        "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
        "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"
    };
    if (equal(s, "hs"))
        return 2;
    if (equal(s, "lo"))
        return 3;
    for (int i = 0; i < 16; ++i) {
        if (equal(s, names[i]))
            return i;
    }
    return -1;
}

static int branch(struct assembler *as, unsigned word, int kind, char *target)
{
    struct expression expr;
    return parse_expression(as, target, &expr) && link_at(as, kind, expr) &&
           instruction(as, word);
}

static int arithmetic(struct assembler *as, const char *op, char **a, int n)
{
    int compare = equal(op, "cmp") || equal(op, "cmn");
    int sub = equal(op, "sub") || equal(op, "subs") || equal(op, "cmp");
    int flags = compare || equal(op, "adds") || equal(op, "subs");
    if (n != (compare ? 2 : 3))
        return fail(as, "invalid arithmetic operands");
    struct register_operand rd, rn, rm;
    if (!reg(a[compare ? 0 : 1], &rn) || (!compare && !reg(a[0], &rd)))
        return fail(as, "invalid arithmetic register");
    if (compare)
        rd = (struct register_operand){31, rn.width, 0};
    if (rd.width != rn.width)
        return fail(as, "arithmetic register widths differ");
    unsigned word = (rn.width == 64 ? 0x80000000u : 0) |
                    (sub ? 0x40000000 : 0) | (flags ? 0x20000000 : 0) |
                    (unsigned)(rn.number << 5 | rd.number);
    long imm;
    if (immediate(a[n - 1], &imm)) {
        unsigned shift = 0;
        if (imm >= 4096 && imm <= 4095 * 4096 && imm % 4096 == 0) {
            shift = 1u << 22;
            imm /= 4096;
        }
        if (imm < 0 || imm > 4095 || (rn.number == 31 && !rn.stack) ||
            (rd.number == 31 && rd.stack == flags))
            return fail(as, "invalid immediate arithmetic operands");
        return instruction(as, word | 0x11000000 | shift | (unsigned)imm << 10);
    }
    if (!reg(a[n - 1], &rm) || rm.width != rn.width || rn.stack || rd.stack || rm.stack)
        return fail(as, "invalid register arithmetic operands");
    return instruction(as, word | 0x0b000000 | (unsigned)rm.number << 16);
}

static int move(struct assembler *as, const char *op, char **a, int n)
{
    struct register_operand rd, rn;
    long value;
    if (n < 2 || n > 3 || !reg(a[0], &rd))
        return fail(as, "invalid move operands");
    unsigned width = rd.width == 64 ? 0x80000000u : 0;
    if (equal(op, "mov") && n == 2 && reg(a[1], &rn)) {
        if (rd.width != rn.width)
            return fail(as, "move register widths differ");
        if (rd.stack || rn.stack) {
            if ((rd.number == 31 && !rd.stack) || (rn.number == 31 && !rn.stack))
                return fail(as, "cannot move between stack and zero registers");
            return instruction(as, width | 0x11000000 | (unsigned)(rn.number << 5 | rd.number));
        }
        return instruction(as, width | 0x2a0003e0 | (unsigned)(rn.number << 16 | rd.number));
    }
    if (rd.stack || !immediate(a[1], &value))
        return fail(as, "invalid immediate move operands");
    unsigned long bits = (unsigned long)value;
    long shift = 0;
    unsigned opcode = 0x52800000;
    if (equal(op, "mov")) {
        if (n != 2 || (rd.width == 32 && (value < -2147483648l || value > 0xffffffffl)))
            return fail(as, "invalid move immediate");
        if (rd.width == 32)
            bits &= 0xfffffffful;
        if (value < 0) {
            opcode = 0x12800000;
            bits = ~bits;
            if (rd.width == 32)
                bits &= 0xfffffffful;
        }
        while (bits > 65535 && !(bits & 65535)) {
            bits >>= 16;
            shift += 16;
        }
    } else {
        if (equal(op, "movk"))
            opcode = 0x72800000;
        if (equal(op, "movn"))
            opcode = 0x12800000;
        if (n == 3 && (!prefix(a[2], "lsl ") || !immediate(trim(a[2] + 4), &shift)))
            return fail(as, "expected lsl immediate");
    }
    if (bits > 65535 || shift < 0 || shift >= rd.width || shift % 16)
        return fail(as, "move immediate needs a 16-bit field");
    return instruction(as, width | opcode | (unsigned)(shift / 16) << 21 |
                           (unsigned)bits << 5 | (unsigned)rd.number);
}

static int literal_load(struct assembler *as, struct register_operand rt, char *value)
{
    if (as->literal_count == LITERAL_LIMIT)
        return fail(as, "too many pending literals");
    struct literal *entry = as->literals + as->literal_count++;
    if (!parse_expression(as, value, &entry->value))
        return 0;
    entry->offset = as->sections[as->current].size;
    entry->section = as->current;
    entry->width = rt.width;
    entry->reg = rt.number;
    entry->line = as->line;
    return instruction(as, (rt.width == 64 ? 0x58000000u : 0x18000000u) | (unsigned)rt.number);
}

static int memory_register(char *s, int pair, struct register_operand *out)
{
    if (!pair || *s != 'q')
        return reg(s, out);
    long n;
    ++s;
    if (!digit(*s) || !number(&s, &n) || *s || n < 0 || n > 31)
        return 0;
    out->number = (int)n;
    out->width = 128;
    out->stack = 0;
    return 1;
}

static int memory(struct assembler *as, const char *op, char **a, int n)
{
    int pair = equal(op, "ldp") || equal(op, "stp");
    int load = *op == 'l';
    int base_index = pair ? 2 : 1;
    struct register_operand rt, rt2, rn;
    if (n < base_index + 1 || n > base_index + 2 || !memory_register(a[0], pair, &rt) || rt.stack)
        return fail(as, "invalid load/store operands");
    char *address = a[base_index];
    if (load && !pair && n == 2 && *address != '[') {
        if (*address == '=')
            return literal_load(as, rt, address + 1);
        return branch(as, (rt.width == 64 ? 0x58000000u : 0x18000000u) |
                      (unsigned)rt.number, LD_PREL_LO19, address);
    }
    if (pair && (!memory_register(a[1], pair, &rt2) || rt2.stack || rt.width != rt2.width))
        return fail(as, "invalid register pair");
    long len = length(address);
    int post = n == base_index + 2;
    int pre = len > 0 && address[len - 1] == '!';
    if (len < 3 + pre || *address != '[' || address[len - 1 - pre] != ']' || (post && pre))
        return fail(as, "invalid load/store address");
    address[len - 1 - pre] = 0;
    char *inner[2];
    int count = operands(as, trim(address + 1), inner, 2);
    long offset = 0;
    if (count < 1 || !reg(inner[0], &rn) || rn.width != 64 || (rn.number == 31 && !rn.stack))
        return fail(as, "invalid base register");
    if ((post && (count != 1 || !immediate(a[base_index + 1], &offset))) ||
        (count == 2 && !immediate(inner[1], &offset)))
        return fail(as, "invalid load/store offset");
    unsigned registers = (unsigned)(rt.number | rn.number << 5);
    int scale = rt.width / 8;
    if (pair) {
        if (offset % scale || !bits_fit(offset / scale, 7))
            return fail(as, "register pair offset out of range");
        unsigned encoding = post ? 0x28800000 : pre ? 0x29800000 : 0x29000000;
        return instruction(as, encoding | (rt.width == 128 ? 0x84000000u : rt.width == 64 ? 0x80000000u : 0) |
                               (unsigned)load << 22 | ((unsigned)(offset / scale) & 127) << 15 |
                               (unsigned)rt2.number << 10 | registers);
    }
    unsigned encoding = rt.width == 64 ? 0xc0000000u : 0x80000000u;
    encoding |= (unsigned)load << 22;
    if (!pre && !post && offset >= 0 && offset % scale == 0 && offset / scale < 4096)
        return instruction(as, encoding | 0x39000000 | (unsigned)(offset / scale) << 10 | registers);
    if (!bits_fit(offset, 9))
        return fail(as, "load/store offset out of range");
    unsigned mode = post ? 0x400 : pre ? 0xc00 : 0;
    return instruction(as, encoding | 0x38000000 | ((unsigned)offset & 511) << 12 |
                           mode | registers);
}

static int system_instruction(struct assembler *as, const char *op, char **a, int n)
{
    static const struct {
        const char *name;
        unsigned field;
    } registers[] = {
        {"sp_el0", 0xc208}, {"elr_el1", 0xc201}, {"spsr_el1", 0xc200},
        {"tpidr_el0", 0xde82}, {"tpidrro_el0", 0xde83}, {"ttbr0_el1", 0xc100},
        {"vbar_el1", 0xc600}, {"mair_el1", 0xc510}, {"tcr_el1", 0xc102},
        {"sctlr_el1", 0xc080}, {"cpacr_el1", 0xc082}, {"cntv_tval_el0", 0xdf18},
        {"cntv_ctl_el0", 0xdf19}, {"cntpct_el0", 0xdf01}, {"cntfrq_el0", 0xdf00},
        {"esr_el1", 0xc290}, {"fpcr", 0xda20}, {"fpsr", 0xda21}
    };
    if (n != 2)
        return fail(as, "invalid system register operands");
    int read = equal(op, "mrs");
    char *system = a[read ? 1 : 0];
    long imm;
    if (!read && (equal(system, "daifset") || equal(system, "daifclr"))) {
        if (!immediate(a[1], &imm) || imm < 0 || imm > 15)
            return fail(as, "invalid interrupt mask");
        return instruction(as, (equal(system, "daifset") ? 0xd50340dfu : 0xd50340ffu) |
                               (unsigned)imm << 8);
    }
    struct register_operand rt;
    if (!reg(a[read ? 0 : 1], &rt) || rt.stack || rt.width != 64)
        return fail(as, "invalid system register transfer");
    for (unsigned i = 0; i < sizeof registers / sizeof registers[0]; ++i) {
        if (equal(system, registers[i].name))
            return instruction(as, (read ? 0xd5200000u : 0xd5000000u) |
                                   registers[i].field << 5 | (unsigned)rt.number);
    }
    return fail(as, "unsupported system register");
}

static int logical_mask(unsigned long bits, int width, unsigned *out)
{
    /* A logical immediate replicates one rotated run of ones. */
    unsigned long width_mask = width == 64 ? ~0ul : 0xfffffffful;
    bits &= width_mask;
    if (!bits || bits == width_mask)
        return 0;
    for (int size = 2; size <= width; size *= 2) {
        unsigned long mask = size == 64 ? ~0ul : (1ul << size) - 1;
        unsigned long chunk = bits & mask;
        unsigned long repeated = chunk;
        for (int pos = size; pos < width; pos += size)
            repeated |= chunk << pos;
        if (repeated != bits)
            continue;
        for (int ones = 1; ones < size; ++ones) {
            unsigned long rotated = (1ul << ones) - 1;
            for (int rotation = 0; rotation < size; ++rotation) {
                if (rotated == chunk) {
                    unsigned imms = (unsigned)(-(size * 2) | (ones - 1)) & 63;
                    *out = (size == 64 ? 1u << 22 : 0) |
                           (unsigned)rotation << 16 | imms << 10;
                    return 1;
                }
                rotated = (rotated >> 1 | (rotated & 1) << (size - 1)) & mask;
            }
        }
        return 0;
    }
    return 0;
}

static int logical(struct assembler *as, const char *op, char **a, int n)
{
    struct register_operand rd, rn, rm;
    if (n != 3 || !reg(a[0], &rd) || !reg(a[1], &rn) ||
        rd.width != rn.width || rn.stack || rd.stack)
        return fail(as, "invalid logical operands");
    int kind = equal(op, "and") ? 0 : equal(op, "orr") ? 1 : 2;
    unsigned word = (rd.width == 64 ? 0x80000000u : 0) | (unsigned)kind << 29 |
                    (unsigned)(rn.number << 5 | rd.number);
    long imm;
    if (immediate(a[2], &imm)) {
        unsigned fields;
        if ((rd.width == 32 && (imm < -2147483648l || imm > 0xffffffffl)) ||
            !logical_mask((unsigned long)imm, rd.width, &fields))
            return fail(as, "unencodable logical immediate");
        return instruction(as, word | 0x12000000 | fields);
    }
    if (!reg(a[2], &rm) || rm.width != rd.width || rm.stack)
        return fail(as, "invalid logical register");
    return instruction(as, word | 0x0a000000 | (unsigned)rm.number << 16);
}

static int assemble_instruction(struct assembler *as, const char *op, char **a, int n)
{
    if (equal(op, "b") || equal(op, "bl")) {
        int call = op[1] == 'l';
        if (n != 1)
            return fail(as, "expected branch target");
        return branch(as, call ? 0x94000000u : 0x14000000u, call ? CALL26 : JUMP26, a[0]);
    }
    if (prefix(op, "b.")) {
        int cond = condition(op + 2);
        if (n != 1 || cond < 0)
            return fail(as, "invalid conditional branch");
        return branch(as, 0x54000000 | (unsigned)cond, CONDBR19, a[0]);
    }
    if (equal(op, "cbz") || equal(op, "cbnz")) {
        struct register_operand rt;
        if (n != 2 || !reg(a[0], &rt) || rt.stack)
            return fail(as, "invalid compare-and-branch operands");
        return branch(as, 0x34000000 | (rt.width == 64 ? 0x80000000u : 0) |
                      (equal(op, "cbnz") ? 0x01000000 : 0) | (unsigned)rt.number,
                      CONDBR19, a[1]);
    }
    if (equal(op, "add") || equal(op, "adds") || equal(op, "sub") ||
        equal(op, "subs") || equal(op, "cmp") || equal(op, "cmn"))
        return arithmetic(as, op, a, n);
    if (equal(op, "mov") || equal(op, "movz") || equal(op, "movn") || equal(op, "movk"))
        return move(as, op, a, n);
    if (equal(op, "and") || equal(op, "orr") || equal(op, "eor"))
        return logical(as, op, a, n);
    if (equal(op, "ldr") || equal(op, "str") || equal(op, "ldp") || equal(op, "stp"))
        return memory(as, op, a, n);
    if (equal(op, "mrs") || equal(op, "msr"))
        return system_instruction(as, op, a, n);
    if (equal(op, "ret") || equal(op, "br") || equal(op, "blr")) {
        struct register_operand rt;
        int ret = equal(op, "ret");
        if (!n && ret)
            return instruction(as, 0xd65f03c0u);
        if (n != 1 || !reg(a[0], &rt) || rt.width != 64 || rt.stack)
            return fail(as, "invalid indirect branch register");
        unsigned word = ret ? 0xd65f0000u : equal(op, "br") ? 0xd61f0000u : 0xd63f0000u;
        return instruction(as, word | (unsigned)rt.number << 5);
    }
    if (equal(op, "svc") || equal(op, "hvc") || equal(op, "brk")) {
        long imm;
        if (n != 1 || !immediate(a[0], &imm) || imm < 0 || imm > 65535)
            return fail(as, "invalid exception immediate");
        unsigned word = equal(op, "svc") ? 0xd4000001u :
                        equal(op, "hvc") ? 0xd4000002u : 0xd4200000u;
        return instruction(as, word | (unsigned)imm << 5);
    }
    if (equal(op, "nop") || equal(op, "wfi") || equal(op, "eret") || equal(op, "isb")) {
        if (n && !(equal(op, "isb") && n == 1 && equal(a[0], "sy")))
            return fail(as, "unexpected instruction operand");
        unsigned word = equal(op, "nop") ? 0xd503201fu : equal(op, "wfi") ? 0xd503207fu :
                        equal(op, "eret") ? 0xd69f03e0u : 0xd5033fdfu;
        return instruction(as, word);
    }
    if (equal(op, "dmb") || equal(op, "dsb")) {
        if (n != 1)
            return fail(as, "expected barrier domain");
        int domain = equal(a[0], "sy") ? 15 : equal(a[0], "ish") ? 11 :
                     equal(a[0], "ishst") ? 10 : equal(a[0], "ishld") ? 9 : -1;
        if (domain < 0)
            return fail(as, "unsupported barrier domain");
        return instruction(as, (equal(op, "dmb") ? 0xd50330bfu : 0xd503309fu) |
                               (unsigned)domain << 8);
    }
    if (equal(op, "ic") && n == 1 && equal(a[0], "iallu"))
        return instruction(as, 0xd508751fu);
    if (equal(op, "tlbi") && n == 1 && equal(a[0], "vmalle1"))
        return instruction(as, 0xd508871fu);
    return fail(as, "unsupported instruction");
}

static int flush_pool(struct assembler *as)
{
    struct section *section = as->sections + as->current;
    for (int i = 0; i < as->literal_count; ++i) {
        struct literal *entry = as->literals + i;
        if (entry->section != as->current)
            continue;
        as->line = entry->line;
        int bytes = entry->width / 8;
        if (!mapping(as, 2) || !align_section(as, bytes))
            return 0;
        long distance = (section->size - entry->offset) / 4;
        if (!bits_fit(distance, 19))
            return fail(as, "literal pool is out of range");
        unsigned word = entry->width == 64 ? 0x58000000u : 0x18000000u;
        elf_put(section->bytes + entry->offset, word | ((unsigned)distance & 0x7ffff) << 5 |
                (unsigned)entry->reg, 4);
        if (entry->value.symbol && !link_at(as, bytes == 8 ? ABS64 : ABS32, entry->value))
            return 0;
        if (!emit(as, entry->value.symbol ? 0 : entry->value.addend, bytes))
            return 0;
        entry->section = 0;
    }
    return 1;
}

static int section_directive(struct assembler *as, char **a, int n)
{
    if (n < 1 || n > 3 || *a[0] != '.')
        return fail(as, "invalid section directive");
    int flags = 0;
    int type = 1;
    if (prefix(a[0], ".text"))
        flags = 6;
    if (prefix(a[0], ".rodata"))
        flags = 2;
    if (prefix(a[0], ".data"))
        flags = 3;
    if (prefix(a[0], ".bss")) {
        flags = 3;
        type = 8;
    }
    if (n >= 2) {
        char *p = a[1];
        flags = 0;
        if (*p++ != '"')
            return fail(as, "expected quoted section flags");
        while (*p && *p != '"') {
            if (*p == 'a')
                flags |= 2;
            else if (*p == 'x')
                flags |= 4;
            else if (*p == 'w')
                flags |= 1;
            else
                return fail(as, "unsupported section flag");
            ++p;
        }
        if (*p != '"' || p[1])
            return fail(as, "invalid section flags");
    }
    if (n == 3) {
        if (equal(a[2], "%nobits") || equal(a[2], "@nobits"))
            type = 8;
        else if (equal(a[2], "%progbits") || equal(a[2], "@progbits"))
            type = 1;
        else
            return fail(as, "unsupported section type");
    }
    return select_section(as, a[0], flags, type);
}

static int named_symbol(struct assembler *as, const char *name)
{
    if (!*name || digit(*name))
        return fail(as, "invalid symbol name");
    for (const char *p = name; *p; ++p) {
        if (!name_char(*p))
            return fail(as, "invalid symbol name");
    }
    return mapped_symbol(as, name);
}

static int directive(struct assembler *as, const char *op, char **a, int n)
{
    if (equal(op, ".section"))
        return section_directive(as, a, n);
    if (equal(op, ".text") || equal(op, ".rodata") || equal(op, ".data") || equal(op, ".bss")) {
        if (n)
            return fail(as, "unexpected section operand");
        int flags = equal(op, ".text") ? 6 : equal(op, ".rodata") ? 2 : 3;
        return select_section(as, op, flags, equal(op, ".bss") ? 8 : 1);
    }
    if (equal(op, ".global") || equal(op, ".globl") || equal(op, ".extern")) {
        if (!n)
            return fail(as, "expected symbol name");
        for (int i = 0; i < n; ++i) {
            int id = named_symbol(as, a[i]);
            if (!id)
                return 0;
            as->symbols[id].global = 1;
        }
        return 1;
    }
    if (equal(op, ".type") || equal(op, ".size")) {
        if (n != 2)
            return fail(as, "invalid symbol attribute");
        int id = named_symbol(as, a[0]);
        if (!id)
            return 0;
        struct symbol *symbol = as->symbols + id;
        if (equal(op, ".type")) {
            char *type = a[1];
            if (*type == '%' || *type == '@')
                ++type;
            symbol->type = equal(type, "function") ? 2 : equal(type, "object") ? 1 : 0;
            return symbol->type || equal(type, "notype") || fail(as, "unsupported symbol type");
        }
        if (immediate(a[1], &symbol->size) && symbol->size >= 0)
            return 1;
        char *tail = a[1];
        if (*tail++ == '.' && *trim(tail) == '-' && equal(trim(trim(tail) + 1), a[0]) &&
            symbol->section == as->current) {
            symbol->size = as->sections[as->current].size - symbol->value;
            return 1;
        }
        return fail(as, "unsupported symbol size expression");
    }
    if (equal(op, ".balign") || equal(op, ".align") || equal(op, ".p2align")) {
        long alignment;
        if (n != 1 || !immediate(a[0], &alignment))
            return fail(as, "expected alignment");
        if (!equal(op, ".balign")) {
            if (alignment < 0 || alignment > 16)
                return fail(as, "alignment exponent out of range");
            alignment = 1l << alignment;
        }
        return align_section(as, alignment);
    }
    if (equal(op, ".ltorg") || equal(op, ".pool"))
        return n ? fail(as, "unexpected literal pool operand") : flush_pool(as);
    if (equal(op, ".zero") || equal(op, ".space") || equal(op, ".skip")) {
        long bytes;
        if (n != 1 || !immediate(a[0], &bytes) || bytes < 0 || bytes > SECTION_BYTES)
            return fail(as, "expected bounded zero fill");
        if (!bytes || !mapping(as, 2))
            return !bytes;
        while (bytes--) {
            if (!emit(as, 0, 1))
                return 0;
        }
        return 1;
    }
    int bytes = equal(op, ".byte") ? 1 : equal(op, ".hword") || equal(op, ".short") ? 2 :
                equal(op, ".word") || equal(op, ".long") ? 4 :
                equal(op, ".quad") || equal(op, ".xword") ? 8 : 0;
    int inst = equal(op, ".inst");
    if ((!bytes && !inst) || !n)
        return fail(as, "unsupported directive or missing directive operand");
    for (int i = 0; i < n; ++i) {
        if (inst) {
            long word;
            if (!immediate(a[i], &word) || word < 0 || word > 0xffffffffl)
                return fail(as, "invalid instruction word");
            if (!instruction(as, (unsigned)word))
                return 0;
            continue;
        }
        struct expression expr;
        if (!parse_expression(as, a[i], &expr) || !mapping(as, 2))
            return 0;
        if (expr.symbol) {
            if (bytes < 4 || as->sections[as->current].type == 8)
                return fail(as, "invalid relocatable data field");
            if (!link_at(as, bytes == 8 ? ABS64 : ABS32, expr))
                return 0;
        }
        if (!emit(as, expr.symbol ? 0 : expr.addend, bytes))
            return 0;
    }
    return 1;
}

struct expansion {
    const struct macro *macro;
    char **args;
};

static int expand_line(struct assembler *as, const struct expansion *exp,
                       const char *line, char *out)
{
    long used = 0;
    while (*line) {
        const char *text = line;
        long bytes = 1;
        if (exp && *line == '\\') {
            const char *name = ++line;
            while (name_char(*line))
                ++line;
            long len = line - name;
            int param = 0;
            while (param < exp->macro->count) {
                const char *candidate = exp->macro->params[param];
                long i = 0;
                while (i < len && candidate[i] && candidate[i] == name[i])
                    ++i;
                if (i == len && !candidate[i])
                    break;
                ++param;
            }
            if (!len || param == exp->macro->count)
                return fail(as, "unknown macro parameter");
            text = exp->args[param];
            bytes = length(text);
            if (prefix(line, "\\()"))
                line += 3;
        } else {
            ++line;
        }
        if (bytes >= LINE_LENGTH - used)
            return fail(as, "assembly line too long");
        elf_copy(out + used, text, bytes);
        used += bytes;
    }
    out[used] = 0;
    return 1;
}

static int is_directive(const char *line, const char *op)
{
    while (space(*line))
        ++line;
    if (!prefix(line, op))
        return 0;
    char end = line[length(op)];
    return !end || space(end);
}

static int block_end(struct assembler *as, int first, int end, const char *op, const char *close)
{
    int depth = 1;
    for (int i = first; i < end; ++i) {
        if (is_directive(as->lines[i], op))
            ++depth;
        if (is_directive(as->lines[i], close) && !--depth)
            return i;
    }
    fail(as, "unterminated macro or repetition");
    return -1;
}

static int define_macro(struct assembler *as, char *decl, int first, int end)
{
    char *tail = decl;
    while (name_char(*tail))
        ++tail;
    if (tail == decl || (*tail && !space(*tail)))
        return fail(as, "invalid macro name");
    if (as->macro_count == MACRO_LIMIT)
        return fail(as, "too many macros");
    char *params = tail;
    if (*tail) {
        *tail = 0;
        params = trim(tail + 1);
    }
    for (int i = 0; i < as->macro_count; ++i) {
        if (equal(as->macros[i].name, decl))
            return fail(as, "macro already defined");
    }
    struct macro *macro = as->macros + as->macro_count++;
    if (!copy_name(as, macro->name, decl))
        return 0;
    char *args[OPERAND_LIMIT];
    macro->count = operands(as, params, args, OPERAND_LIMIT);
    if (macro->count < 0)
        return 0;
    for (int i = 0; i < macro->count; ++i) {
        if (!copy_name(as, macro->params[i], args[i]))
            return 0;
        for (char *p = args[i]; *p; ++p) {
            if (!name_char(*p))
                return fail(as, "invalid macro parameter");
        }
    }
    macro->start = first;
    macro->end = end;
    return 1;
}

static int assemble_lines(struct assembler *as, int first, int end, const struct expansion *exp,
                          int depth)
{
    if (depth >= EXPANSION_LIMIT)
        return fail(as, "macro or repetition nesting is too deep");
    for (int index = first; index < end; ++index) {
        as->line = index + 1;
        if (--as->budget < 0)
            return fail(as, "too many expanded lines");
        char buffer[LINE_LENGTH];
        if (!expand_line(as, exp, as->lines[index], buffer))
            return 0;
        char *op = trim(buffer);
        while (*op) {
            char *tail = op;
            while (name_char(*tail))
                ++tail;
            char *colon = tail;
            while (space(*colon))
                ++colon;
            if (tail == op)
                return fail(as, "invalid operation or label");
            if (*colon != ':')
                break;
            *tail = 0;
            if (!define_label(as, op))
                return 0;
            op = trim(colon + 1);
        }
        if (!*op)
            continue;
        char *rest = op;
        while (*rest && !space(*rest))
            ++rest;
        if (*rest) {
            *rest++ = 0;
            rest = trim(rest);
        }
        if (equal(op, ".macro") || equal(op, ".rept")) {
            int macro = equal(op, ".macro");
            int stop = block_end(as, index + 1, end, op, macro ? ".endm" : ".endr");
            if (stop < 0)
                return 0;
            if (macro) {
                if (!define_macro(as, rest, index + 1, stop))
                    return 0;
            } else {
                long count;
                if (!immediate(rest, &count) || count < 0 || count > LINE_BUDGET)
                    return fail(as, "invalid repetition count");
                while (count--) {
                    if (--as->budget < 0 || !assemble_lines(as, index + 1, stop, exp, depth + 1))
                        return fail(as, "too many expanded lines");
                }
            }
            index = stop;
            continue;
        }
        char *args[OPERAND_LIMIT];
        int n = operands(as, rest, args, OPERAND_LIMIT);
        if (n < 0)
            return 0;
        if (*op == '.') {
            if (!directive(as, op, args, n))
                return 0;
            continue;
        }
        int i = 0;
        while (i < as->macro_count && !equal(op, as->macros[i].name))
            ++i;
        if (i == as->macro_count) {
            if (!assemble_instruction(as, op, args, n))
                return 0;
            continue;
        }
        const struct macro *macro = as->macros + i;
        if (n != macro->count)
            return fail(as, "wrong number of macro operands");
        struct expansion child = {macro, args};
        if (!assemble_lines(as, macro->start, macro->end, &child, depth + 1))
            return 0;
    }
    return 1;
}

static int split_lines(struct assembler *as, long bytes)
{
    int count = 1;
    int block = 0;
    int quoted = 0;
    as->lines[0] = as->source;
    for (long i = 0; i < bytes; ++i) {
        char *p = as->source + i;
        if (!*p) {
            as->line = count;
            return fail(as, "NUL in assembly source");
        }
        if (*p == '\n') {
            *p = 0;
            quoted = 0;
            if (i + 1 < bytes) {
                if (count == LINE_LIMIT) {
                    as->line = count;
                    return fail(as, "too many source lines");
                }
                as->lines[count++] = p + 1;
            }
            continue;
        }
        if (block) {
            if (*p == '*' && p[1] == '/') {
                p[0] = p[1] = ' ';
                ++i;
                block = 0;
            } else {
                *p = ' ';
            }
        } else if (*p == '"') {
            quoted = !quoted;
        } else if (!quoted && *p == '/' && p[1] == '*') {
            p[0] = p[1] = ' ';
            ++i;
            block = 1;
        } else if (!quoted && *p == '/' && p[1] == '/') {
            while (i < bytes && as->source[i] != '\n')
                as->source[i++] = ' ';
            --i;
        }
    }
    as->line = count;
    if (block)
        return fail(as, "unterminated block comment");
    return count;
}

static unsigned get_word(const char *p)
{
    return (unsigned)(unsigned char)p[0] | (unsigned)(unsigned char)p[1] << 8 |
           (unsigned)(unsigned char)p[2] << 16 | (unsigned)(unsigned char)p[3] << 24;
}

static int resolve_fixups(struct assembler *as)
{
    for (int i = 0; i < as->fixup_count; ++i) {
        struct fixup *fixup = as->fixups + i;
        struct symbol *symbol = as->symbols + fixup->value.symbol;
        struct section *section = as->sections + fixup->section;
        as->line = fixup->line;
        if (fixup->value.symbol && !symbol->section &&
            (!symbol->name[0] || prefix(symbol->name, ".L")))
            return fail(as, "undefined local label");
        int absolute = fixup->kind == ABS64 || fixup->kind == ABS32;
        if (absolute || (fixup->value.symbol && symbol->section != fixup->section)) {
            ++section->relocation_count;
            continue;
        }
        long delta = fixup->value.addend;
        if (fixup->value.symbol) {
            if (delta < -2 * SECTION_BYTES || delta > 2 * SECTION_BYTES)
                return fail(as, "branch or literal target out of range");
            delta += symbol->value - fixup->offset;
        }
        int bits = fixup->kind == JUMP26 || fixup->kind == CALL26 ? 26 : 19;
        if (delta % 4 || !bits_fit(delta / 4, bits))
            return fail(as, "branch or literal target out of range");
        unsigned field = (unsigned)(delta / 4) & ((1u << bits) - 1);
        char *location = section->bytes + fixup->offset;
        elf_put(location, get_word(location) | field << (bits == 26 ? 0 : 5), 4);
        fixup->kind = 0;
    }
    return 1;
}

static int global_symbol(const struct symbol *symbol)
{
    return symbol->global || !symbol->section;
}

static char *pack_elf(struct assembler *as, long *output_size)
{
    int next_section = as->section_count + 1;
    long pos = ELF_HEADER;
    long names_size = 1;
    for (int i = 1; i <= as->section_count; ++i) {
        struct section *section = as->sections + i;
        pos = elf_align(pos, section->alignment);
        section->offset = pos;
        if (section->type != 8)
            pos += section->size;
        section->name_offset = names_size;
        names_size += length(section->name) + 1;
        if (section->relocation_count)
            section->relocation_section = next_section++;
    }
    pos = elf_align(pos, 8);
    long relocs_at = pos;
    for (int i = 1; i <= as->section_count; ++i) {
        struct section *section = as->sections + i;
        pos += section->relocation_count * ELF_RELA;
        if (section->relocation_count)
            names_size += 5 + length(section->name) + 1;
    }
    int symtab = next_section++;
    int strtab = next_section++;
    int shstrtab = next_section++;
    long symbol_count = 1 + as->section_count;
    long strings_size = 1;
    for (int i = 1; i <= as->symbol_count; ++i) {
        struct symbol *symbol = as->symbols + i;
        ++symbol_count;
        if (symbol->name[0])
            strings_size += length(symbol->name) + 1;
    }
    long symbols_at = pos;
    long strings_at = symbols_at + symbol_count * ELF_SYMBOL;
    long names_at = strings_at + strings_size;
    long extra_names = names_size;
    names_size += sizeof ".symtab" + sizeof ".strtab" + sizeof ".shstrtab";
    long sections_at = elf_align(names_at + names_size, 8);
    long size = sections_at + next_section * ELF_SECTION;
    if (size > ELF_SEGMENT_LIMIT) {
        fail(as, "object exceeds 256 KiB");
        return 0;
    }
    char *image = user_alloc(size);
    if (!image) {
        fail(as, "out of memory");
        return 0;
    }
    elf_clear(image, size);
    elf_header(image, ELF_REL);
    elf_put(image + 40, sections_at, 8);
    elf_put(image + 58, ELF_SECTION, 2);
    elf_put(image + 60, next_section, 2);
    elf_put(image + 62, shstrtab, 2);
    char *sections = image + sections_at;
    char *names = image + names_at;
    char *symbols = image + symbols_at;
    char *strings = image + strings_at;

    for (int i = 1; i <= as->section_count; ++i) {
        struct section *section = as->sections + i;
        elf_copy(names + section->name_offset, section->name, length(section->name) + 1);
        object_section(sections + i * ELF_SECTION, section->name_offset, section->type,
                       section->flags, section->offset, section->size, 0, 0, section->alignment, 0);
        if (section->bytes)
            elf_copy(image + section->offset, section->bytes, section->size);
        object_symbol(symbols + i * ELF_SYMBOL, 0, 3, i, 0);
    }
    long sym_index = 1 + as->section_count;
    long local_end = sym_index;
    long str_index = 1;
    for (int global = 0; global <= 1; ++global) {
        for (int i = 1; i <= as->symbol_count; ++i) {
            struct symbol *symbol = as->symbols + i;
            if (global_symbol(symbol) != global)
                continue;
            long name_offset = 0;
            if (symbol->name[0]) {
                long bytes = length(symbol->name) + 1;
                elf_copy(strings + str_index, symbol->name, bytes);
                name_offset = str_index;
                str_index += bytes;
            }
            symbol->index = sym_index++;
            char *entry = symbols + symbol->index * ELF_SYMBOL;
            object_symbol(entry, name_offset, global * 16 + symbol->type,
                          symbol->section, symbol->value);
            elf_put(entry + 16, symbol->size, 8);
        }
        if (!global)
            local_end = sym_index;
    }

    long rela_name = 1;
    for (int i = 1; i <= as->section_count; ++i)
        rela_name += length(as->sections[i].name) + 1;
    for (int i = 1; i <= as->section_count; ++i) {
        struct section *target = as->sections + i;
        if (!target->relocation_count)
            continue;
        elf_copy(names + rela_name, ".rela", 5);
        elf_copy(names + rela_name + 5, target->name, length(target->name) + 1);
        long bytes = target->relocation_count * ELF_RELA;
        object_section(sections + target->relocation_section * ELF_SECTION, rela_name, 4,
                       64, relocs_at, bytes, symtab, i, 8, ELF_RELA);
        rela_name += 5 + length(target->name) + 1;
        for (int r = 0; r < as->fixup_count; ++r) {
            struct fixup *fixup = as->fixups + r;
            if (fixup->kind && fixup->section == i) {
                object_reloc(image + relocs_at, fixup->offset, fixup->kind,
                             as->symbols[fixup->value.symbol].index, fixup->value.addend);
                relocs_at += ELF_RELA;
            }
        }
    }
    elf_copy(names + extra_names, ".symtab\0.strtab\0.shstrtab", names_size - extra_names);
    object_section(sections + symtab * ELF_SECTION, extra_names, 2, 0, symbols_at,
                   symbol_count * ELF_SYMBOL, strtab, local_end, 8, ELF_SYMBOL);
    object_section(sections + strtab * ELF_SECTION, extra_names + 8, 3, 0, strings_at,
                   strings_size, 0, 0, 1, 0);
    object_section(sections + shstrtab * ELF_SECTION, extra_names + 16, 3, 0, names_at,
                   names_size, 0, 0, 1, 0);
    *output_size = size;
    return image;
}

static void diagnostic(const struct assembler *as)
{
    char digits[16];
    long i = sizeof digits;
    int line = as->line;
    print("as: ");
    print(as->path);
    if (line > 0) {
        digits[--i] = 0;
        while (line && i > 0) {
            digits[--i] = (char)('0' + line % 10);
            line /= 10;
        }
        print(":");
        print(digits + i);
    }
    print(": ");
    print(as->error);
    print("\n");
}

int main(int argc, char **argv)
{
    int preprocess = argc > 1 && equal(argv[1], "--cpp");
    if (preprocess) {
        --argc;
        ++argv;
    }
    const char *input;
    const char *output;
    if (argc == 3 && !equal(argv[1], "-o")) {
        input = argv[1];
        output = argv[2];
    } else if (argc == 4 && equal(argv[2], "-o")) {
        input = argv[1];
        output = argv[3];
    } else if (argc == 4 && equal(argv[1], "-o")) {
        input = argv[3];
        output = argv[2];
    } else {
        print("Usage: as [--cpp] INPUT.S [-o] OUTPUT.o\n");
        return 1;
    }
    struct assembler *as = user_alloc(sizeof *as);
    char *source = user_alloc(SOURCE_LIMIT + 1);
    if (!as || !source) {
        print("as: out of memory\n");
        return 1;
    }
    elf_clear((char *)as, sizeof *as);
    as->source = source;
    as->path = input;
    as->budget = LINE_BUDGET;
    long bytes = preprocess ? cc_preprocess(input, source, SOURCE_LIMIT) :
                 file_read(input, source, SOURCE_LIMIT);
    if (preprocess && bytes < 0)
        return 1;
    if (bytes < 0 || bytes > SOURCE_LIMIT) {
        fail(as, "cannot read source or source exceeds 64 KiB");
        diagnostic(as);
        return 1;
    }
    source[bytes] = 0;
    int lines = split_lines(as, bytes);
    if (lines && select_section(as, ".text", 6, 1) &&
        assemble_lines(as, 0, lines, 0, 0)) {
        as->line = 0;
        for (as->current = 1; as->current <= as->section_count; ++as->current) {
            if (!flush_pool(as))
                break;
        }
        if (!as->error && resolve_fixups(as)) {
            long size;
            as->line = 0;
            char *image = pack_elf(as, &size);
            if (image) {
                if (file_write(output, image, size, 0) == size)
                    return 0;
                fail(as, "cannot write object");
            }
        }
    }
    diagnostic(as);
    return 1;
}
