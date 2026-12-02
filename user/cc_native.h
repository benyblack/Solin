/* Lower the compiler's internal operations directly to AArch64. Values on
   the expression stack occupy 16 bytes so SP stays aligned at every call.
   x29 addresses the frame record and x0-x9 are temporary registers. */
static char *native_text;
static char *native_image;
static long native_image_bytes;
static long native_object;
static long native_bytes;
static long *native_offsets;
static long *native_symbols;
static long native_symbol_count;
static long *native_relocs;
static long native_reloc_count;
static long native_frame;

static void instruction(long high, long low)
{
    if (native_bytes >= NATIVE_TEXT_LIMIT) {
        error("native code is too large");
        return;
    }
    if (native_text)
        write_word(native_text + native_bytes, high * 65536 + low);
    native_bytes = native_bytes + 4;
}

static void push(void)
{
    instruction(0xf81f, 0x0fe0);  /* str x0, [sp, #-16]! */
}

static void pop(long reg)
{
    instruction(0xf841, 0x07e0 + reg);  /* ldr reg, [sp], #16 */
}

static void adjust_sp(long high, long bytes)
{
    if (bytes)
        instruction(high, 0x03ff + bytes * 1024);
}

static void load_register(long reg, long base, long bytes)
{
    instruction(0xf940, bytes * 128 + base * 32 + reg);
}

static void store_register(long reg, long bytes)
{
    instruction(0xf900, bytes * 128 + 31 * 32 + reg);
}

static void frame_start(long shape)
{
    long slots;
    long args;
    long i;
    slots = shape / 256;
    args = shape % 256;
    native_frame = (slots + 1) / 2 * 16;
    instruction(0xa9bf, 0x7bfd);  /* stp x29, x30, [sp, #-16]! */
    instruction(0x9100, 0x03fd);  /* mov x29, sp */
    adjust_sp(0xd100, native_frame);
    i = 0;
    while (i < args && i < 8) {
        store_register(i, i * 8);
        i = i + 1;
    }
    while (i < args) {
        load_register(9, 29, 16 + (i - 8) * 8);
        store_register(9, i * 8);
        i = i + 1;
    }
    while (i < slots) {
        store_register(31, i * 8);  /* Preserve zero-initialized local slots. */
        i = i + 1;
    }
}

static void add_symbol(long *symbol, long section, long value, long arity)
{
    long *out;
    out = native_symbols + native_symbol_count * OBJ_SYM_FIELDS;
    symbol[S_OBJECT] = native_symbol_count;
    native_symbol_count = native_symbol_count + 1;
    out[OBJ_SYM_NAME] = symbol[S_NAME];
    out[OBJ_SYM_LENGTH] = symbol[S_LENGTH];
    out[OBJ_SYM_SECTION] = section;
    out[OBJ_SYM_VALUE] = value;
    out[OBJ_SYM_ARITY] = arity;
}

static void add_reloc(long kind, long index, long addend)
{
    long *out;
    if (native_relocs) {
        out = native_relocs + native_reloc_count * OBJ_REL_FIELDS;
        out[OBJ_REL_OFFSET] = native_bytes;
        out[OBJ_REL_KIND] = kind;
        out[OBJ_REL_SYMBOL] = index;
        out[OBJ_REL_ADDEND] = addend;
    }
    native_reloc_count = native_reloc_count + 1;
}

static long relative(long target, long span)
{
    long delta;
    if (!native_text)
        return 0;
    delta = (native_offsets[target] - native_bytes) / 4;
    if (delta < 0)
        delta = delta + span;
    return delta;
}

static void branch(long high, long target)
{
    instruction(high, relative(target, 67108864));
}

static void emit_call(long op, long value)
{
    long args;
    long stack_bytes;
    long i;
    if (op == IR_CALL)
        args = operand(value) % 256;
    else if (op == IR_SYSCALL)
        args = value % 256;
    else
        args = symbols[value * S_FIELDS + S_ARITY];

    /* AAPCS64 passes up to eight arguments in x0-x7. Copy any remaining
       arguments into their packed stack locations below the evaluated values. */
    stack_bytes = 0;
    if (args > 8)
        stack_bytes = (args - 7) / 2 * 16;
    adjust_sp(0xd100, stack_bytes);
    i = 0;
    while (i < args && i < 8) {
        load_register(i, 31, stack_bytes + (args - 1 - i) * 16);
        i = i + 1;
    }
    while (i < args) {
        load_register(9, 31, stack_bytes + (args - 1 - i) * 16);
        store_register(9, (i - 8) * 8);
        i = i + 1;
    }
    if (op == IR_CALL) {
        branch(0x9400, value);  /* bl */
    } else if (op == IR_SYSCALL) {
        instruction(0xd280, value / 256 * 32 + 8);  /* movz x8, syscall */
        instruction(0xd400, 0x0001);                /* svc #0 */
    } else {
        add_reloc(OBJ_CALL26, symbols[value * S_FIELDS + S_OBJECT], 0);
        instruction(0x9400, 0);
    }
    /* ADD's immediate fits each adjustment separately. */
    adjust_sp(0x9100, stack_bytes);
    adjust_sp(0x9100, args * 16);
    push();
}

static void emit_comparison(long condition)
{
    instruction(0x9a9f, 0x07e0 + condition * 4096);  /* cset x0, inverse(cond) */
}

static void emit_binary(long op)
{
    pop(1);
    pop(0);
    if (op == IR_ADD) {
        instruction(0x8b01, 0);
    } else if (op == IR_SUB) {
        instruction(0xcb01, 0);
    } else if (op == IR_MUL) {
        instruction(0x9b01, 0x7c00);
    } else if (op == IR_DIV) {
        instruction(0x9ac1, 0x0c00);
    } else if (op == IR_MOD) {
        instruction(0x9ac1, 0x0c02);  /* sdiv x2, x0, x1 */
        instruction(0x9b01, 0x8040);  /* msub x0, x2, x1, x0 */
    } else {
        instruction(0xeb01, 0x001f);  /* cmp x0, x1 */
        if (op == IR_EQ)
            emit_comparison(1);
        else if (op == IR_NE)
            emit_comparison(0);
        else if (op == IR_LT)
            emit_comparison(10);
        else if (op == IR_LE)
            emit_comparison(12);
        else if (op == IR_GT)
            emit_comparison(13);
        else
            emit_comparison(11);
    }
    push();
}

static void emit_address(long op, long value)
{
    long index;
    long addend;
    long address;
    long *symbol;
    address = 0;
    if (op == IR_STRING) {
        index = -OBJ_RODATA;
        addend = value;
        address = ELF_DATA_ADDR + addend;
    } else {
        symbol = symbols + value * S_FIELDS;
        if (symbol[S_KIND] == SY_EXTERNAL_DATA) {
            if (!native_object) {
                error("referenced global has no definition");
                return;
            }
            index = symbol[S_OBJECT];
            addend = 0;
        } else {
            index = -OBJ_BSS;
            addend = symbol[S_VALUE] * 8;
            address = ELF_DATA_ADDR + elf_align(literal_count, 8) + addend;
        }
    }
    if (native_object) {
        add_reloc(OBJ_ADDRESS32, index, addend);
        address = 0;
    }
    instruction(0xd280, address % 65536 * 32);  /* movz x0, low16 */
    instruction(0xf2a0, address / 65536 * 32);  /* movk x0, high16, lsl #16 */
    push();
}

static void lower(long op, long value)
{
    if (op == IR_CONST) {
        instruction(0xd280, value % 65536 * 32);
        if (value >= 65536)
            instruction(0xf2a0, value / 65536 * 32);
        push();
    } else if (op == IR_LOCAL) {
        instruction(0xd100, 0x03a0 + (native_frame - value) * 1024);
        push();
    } else if (op == IR_GLOBAL || op == IR_STRING) {
        emit_address(op, value);
    } else if (op == IR_LOAD8 || op == IR_LOAD64) {
        pop(0);
        instruction(op == IR_LOAD8 ? 0x3940 : 0xf940, 0);
        push();
    } else if (op == IR_STORE8 || op == IR_STORE64) {
        pop(0);
        pop(1);
        instruction(op == IR_STORE8 ? 0x3900 : 0xf900, 0x0020);
        if (op == IR_STORE8)
            instruction(0x5300, 0x1c00);  /* uxtb w0, w0 */
        push();
    } else if (op == IR_DROP) {
        adjust_sp(0x9100, 16);
    } else if (op == IR_NEG || op == IR_NOT || op == IR_CHAR) {
        pop(0);
        if (op == IR_NEG)
            instruction(0xcb00, 0x03e0);
        else if (op == IR_CHAR)
            instruction(0x5300, 0x1c00);
        else {
            instruction(0xf100, 0x001f);  /* cmp x0, #0 */
            emit_comparison(1);
        }
        push();
    } else if (op >= IR_ADD && op <= IR_GE) {
        emit_binary(op);
    } else if (op == IR_JUMP) {
        branch(0x1400, value);  /* b */
    } else if (op == IR_JZ) {
        pop(0);
        instruction(0xb400, relative(value, 524288) * 32);  /* cbz x0 */
    } else if (op == IR_ENTER) {
        frame_start(value);
    } else if (op == IR_RET) {
        pop(0);
        instruction(0x9100, 0x03bf);  /* mov sp, x29 */
        instruction(0xa8c1, 0x7bfd);  /* ldp x29, x30, [sp], #16 */
        instruction(0xd65f, 0x03c0);  /* ret */
    } else {
        emit_call(op, value);
    }
}

static long prepare_object(void)
{
    long i;
    long *symbol;
    native_text = user_alloc(native_bytes ? native_bytes : 1);
    native_symbols = user_alloc((symbol_count + 1) * OBJ_SYM_FIELDS * 8);
    if (native_reloc_count)
        native_relocs = user_alloc(native_reloc_count * OBJ_REL_FIELDS * 8);
    if (!native_text || !native_symbols || (native_reloc_count && !native_relocs))
        return 0;

    i = 0;
    while (i < symbol_count) {
        symbol = symbols + i * S_FIELDS;
        if (!symbol[S_STATIC]) {
            if (symbol[S_KIND] == SY_FUNCTION && symbol[S_VALUE])
                add_symbol(symbol, OBJ_TEXT, native_offsets[symbol[S_VALUE] - 1], symbol[S_ARITY]);
            else if (symbol[S_KIND] == SY_GLOBAL)
                add_symbol(symbol, OBJ_BSS, symbol[S_VALUE] * 8, -1);
            else if ((symbol[S_KIND] == SY_FUNCTION || symbol[S_KIND] == SY_EXTERNAL_DATA) &&
                     symbol[S_PATCH])
                add_symbol(symbol, OBJ_UNDEFINED, 0,
                    symbol[S_KIND] == SY_FUNCTION ? symbol[S_ARITY] : -1);
        }
        i = i + 1;
    }
    return 1;
}

static long prepare_executable(void)
{
    long start;
    long text;
    long rodata;
    long *symbol;
    text = LINK_START_SIZE + native_bytes;
    rodata = elf_align(literal_count, 8);
    native_image_bytes = link_exec_size(text, rodata);
    if (native_image_bytes < 0 || text > ELF_SEGMENT_LIMIT) {
        error("native executable is too large");
        return 0;
    }
    native_image = user_alloc(native_image_bytes);
    if (!native_image)
        return 0;

    symbol = find("main", 4);
    start = ELF_TEXT_ADDR + LINK_START_SIZE + native_offsets[symbol[S_VALUE] - 1];
    link_startup(native_image, text, rodata, rodata + global_slots * 8, start);
    elf_copy(native_image + native_image_bytes - rodata, literals, literal_count);
    native_text = native_image + LINK_TEXT_FILE_START + LINK_START_SIZE;
    return 1;
}

static long generate_native(long object_only)
{
    long i;
    native_object = object_only;
    native_offsets = user_alloc((code_count + 1) * 8);
    if (!native_offsets)
        return 0;

    /* Lay out every IR instruction first. Calls and jumps can then refer
       directly to native offsets on the second pass. */
    i = 0;
    while (i < code_count && !failed) {
        native_offsets[i] = native_bytes;
        lower((unsigned char)code[i * IR_BYTES], operand(i));
        i = i + 1;
    }
    native_offsets[i] = native_bytes;
    if (failed || !(object_only ? prepare_object() : prepare_executable()))
        return 0;

    native_bytes = 0;
    native_reloc_count = 0;
    i = 0;
    while (i < code_count && !failed) {
        lower((unsigned char)code[i * IR_BYTES], operand(i));
        i = i + 1;
    }
    return !failed;
}
