/* Generated executables start with this native runtime. Include the
   standalone compiler for the shared format constants and text helpers.
   The linker discards the compiler and its writable state. */
#define main compiler_main
#include "cc.c"
#undef main

#include <limits.h>
#include <stdint.h>

long console_read(char *buffer, unsigned long bytes);
long fd_open(const char *path, unsigned long flags);
long fd_read(int fd, void *buffer, unsigned long bytes);
long fd_write(int fd, const void *buffer, unsigned long bytes);
long fd_close(int fd);
long fd_isatty(int fd);

enum { EVAL_SLOTS = 4096, CALL_SLOTS = 256 };

struct call_frame {
    uint32_t pc;
    uint32_t base;
    uint32_t bottom;
};

struct vm {
    const unsigned char *code;
    unsigned instruction_count;
    unsigned strings;
    unsigned string_bytes;
    unsigned heap;
    unsigned frame;
    unsigned pc;
    unsigned depth;
    unsigned used;
    struct call_frame calls[CALL_SLOTS];
    long stack[EVAL_SLOTS];
    unsigned char memory[VM_MEMORY_BYTES];
};

static uint32_t vm_word(const unsigned char *bytes)
{
    uint32_t word;
    __builtin_memcpy(&word, bytes, sizeof(word));
    return word;
}

static void vm_store_long(unsigned char *bytes, long value)
{
    __builtin_memcpy(bytes, &value, sizeof(value));
}

static long vm_load_long(const unsigned char *bytes)
{
    long value;
    __builtin_memcpy(&value, bytes, sizeof(value));
    return value;
}

static long vm_alloc(struct vm *vm, unsigned long bytes)
{
    unsigned place = (vm->heap + 7) & ~7u;
    if (place > vm->frame || bytes > vm->frame - place)
        return 0;
    vm->heap = place + bytes;
    for (unsigned i = place; i < vm->heap; ++i)
        vm->memory[i] = 0;
    return place;
}

static unsigned char *vm_range(struct vm *vm, unsigned long address, unsigned long size)
{
    if (address < 8 || address > VM_MEMORY_BYTES || size > VM_MEMORY_BYTES - address)
        return 0;
    if (address + size <= vm->heap || address >= vm->frame)
        return vm->memory + address;
    return 0;
}

static char *vm_path(struct vm *vm, unsigned long address)
{
    unsigned char *str = vm_range(vm, address, 1);
    if (!str)
        return 0;
    unsigned end = address < vm->heap ? vm->heap : VM_MEMORY_BYTES;
    for (unsigned i = address; i < end; ++i)
        if (!vm->memory[i])
            return (char *)str;
    return 0;
}

static unsigned vm_arg_count(unsigned opcode)
{
    switch (opcode) {
    case VM_ALLOC:
    case VM_FD_CLOSE:
    case VM_FD_ISATTY:
        return 1;
    case VM_FD_OPEN:
    case VM_WRITE:
    case VM_READ:
        return 2;
    case VM_FD_READ:
    case VM_FD_WRITE:
    case VM_READ_FILE:
        return 3;
    case VM_WRITE_FILE:
        return 4;
    }
    return 0;
}

static long vm_syscall(struct vm *vm, unsigned opcode, const long *args)
{
    if (opcode == VM_ALLOC)
        return vm_alloc(vm, args[0]);
    if (opcode == VM_WRITE || opcode == VM_READ) {
        char *buffer = (char *)vm_range(vm, args[0], args[1]);
        if (!buffer)
            return -1;
        if (opcode == VM_WRITE)
            return console_write(buffer, args[1]);
        return console_read(buffer, args[1]);
    }

    if (opcode == VM_FD_CLOSE)
        return fd_close(args[0]);
    if (opcode == VM_FD_ISATTY)
        return fd_isatty(args[0]);
    if (opcode == VM_FD_READ || opcode == VM_FD_WRITE) {
        void *bytes = vm_range(vm, args[1], args[2]);
        if (!bytes && args[2])
            return -1;
        if (opcode == VM_FD_READ)
            return fd_read(args[0], bytes, args[2]);
        return fd_write(args[0], bytes, args[2]);
    }
    char *path = vm_path(vm, args[0]);
    if (opcode == VM_FD_OPEN)
        return path ? fd_open(path, args[1]) : -1;
    void *buffer = vm_range(vm, args[1], args[2]);
    if (!path || !buffer)
        return -1;
    if (opcode == VM_READ_FILE)
        return file_read(path, buffer, args[2]);
    return file_write(path, buffer, args[2], args[3]);
}

static int vm_enter(struct vm *vm, unsigned target)
{
    if (target >= vm->instruction_count || vm->depth == CALL_SLOTS)
        return 0;
    const unsigned char *entry = vm->code + target * VM_INSTRUCTION_BYTES;
    if (vm_word(entry) != VM_ENTER)
        return 0;
    unsigned shape = vm_word(entry + 4);
    unsigned slots = shape / 256;
    unsigned args = shape % 256;
    unsigned base = vm->depth ? vm->calls[vm->depth - 1].base : 0;
    if (args > slots || slots > 255 || vm->used - base < args || slots * 8 > vm->frame - vm->heap)
        return 0;

    vm->used -= args;
    vm->calls[vm->depth++] = (struct call_frame){vm->pc, vm->used, vm->frame};
    vm->frame -= slots * 8;
    for (unsigned i = 0; i < slots; ++i)
        vm_store_long(vm->memory + vm->frame + i * 8, i < args ? vm->stack[vm->used + i] : 0);
    vm->pc = target + 1;
    return 1;
}

static int vm_run(struct vm *vm)
{
    while (vm->pc < vm->instruction_count) {
        const unsigned char *instruction = vm->code + vm->pc++ * VM_INSTRUCTION_BYTES;
        unsigned op = vm_word(instruction);
        unsigned operand = vm_word(instruction + 4);
        struct call_frame *call = &vm->calls[vm->depth - 1];
        unsigned count = vm->used - call->base;
        unsigned char *place;
        long value;
        long left;
        switch (op) {
        case VM_CONST:
        case VM_LOCAL:
        case VM_GLOBAL:
        case VM_STRING:
            if (vm->used == EVAL_SLOTS)
                return -1;
            value = operand;
            if (op == VM_LOCAL) {
                if (operand >= call->bottom - vm->frame)
                    return -1;
                value = vm->frame + operand;
            } else if (op == VM_GLOBAL) {
                if (operand >= vm->strings - 8)
                    return -1;
                value = operand + 8;
            } else if (op == VM_STRING) {
                if (operand >= vm->string_bytes)
                    return -1;
                value = vm->strings + operand;
            }
            vm->stack[vm->used++] = value;
            break;
        case VM_LOAD8:
        case VM_LOAD64:
            if (!count)
                return -1;
            place = vm_range(vm, vm->stack[vm->used - 1], op == VM_LOAD8 ? 1 : 8);
            if (!place)
                return -1;
            vm->stack[vm->used - 1] = op == VM_LOAD8 ? *place : vm_load_long(place);
            break;
        case VM_STORE8:
        case VM_STORE64:
            if (count < 2)
                return -1;
            value = vm->stack[--vm->used];
            place = vm_range(vm, vm->stack[vm->used - 1], op == VM_STORE8 ? 1 : 8);
            if (!place)
                return -1;
            if (op == VM_STORE8)
                value = *place = (unsigned char)value;
            else
                vm_store_long(place, value);
            vm->stack[vm->used - 1] = value;
            break;
        case VM_DROP:
        case VM_NEG:
        case VM_NOT:
        case VM_CHAR:
            if (!count)
                return -1;
            if (op == VM_DROP)
                --vm->used;
            else if (op == VM_NEG)
                vm->stack[vm->used - 1] = 0ul - (unsigned long)vm->stack[vm->used - 1];
            else if (op == VM_NOT)
                vm->stack[vm->used - 1] = !vm->stack[vm->used - 1];
            else
                vm->stack[vm->used - 1] = (unsigned char)vm->stack[vm->used - 1];
            break;
        case VM_ADD:
        case VM_SUB:
        case VM_MUL:
        case VM_DIV:
        case VM_MOD:
        case VM_EQ:
        case VM_NE:
        case VM_LT:
        case VM_LE:
        case VM_GT:
        case VM_GE:
            if (count < 2)
                return -1;
            value = vm->stack[--vm->used];
            left = vm->stack[vm->used - 1];
            switch (op) {
            case VM_ADD: value = (unsigned long)left + (unsigned long)value; break;
            case VM_SUB: value = (unsigned long)left - (unsigned long)value; break;
            case VM_MUL: value = (unsigned long)left * (unsigned long)value; break;
            case VM_DIV:
            case VM_MOD:
                if (!value || (left == LONG_MIN && value == -1))
                    return -1;
                value = op == VM_DIV ? left / value : left % value;
                break;
            case VM_EQ: value = left == value; break;
            case VM_NE: value = left != value; break;
            case VM_LT: value = left < value; break;
            case VM_LE: value = left <= value; break;
            case VM_GT: value = left > value; break;
            case VM_GE: value = left >= value; break;
            }
            vm->stack[vm->used - 1] = value;
            break;
        case VM_JUMP:
            vm->pc = operand;
            break;
        case VM_JZ:
            if (!count)
                return -1;
            if (!vm->stack[--vm->used])
                vm->pc = operand;
            break;
        case VM_CALL:
            if (!vm_enter(vm, operand))
                return -1;
            break;
        case VM_RET:
            if (count != 1)
                return -1;
            value = vm->stack[vm->used - 1];
            if (--vm->depth == 0)
                return value & 255;
            vm->pc = call->pc;
            vm->frame = call->bottom;
            vm->used = call->base;
            vm->stack[vm->used++] = value;
            break;
        case VM_BUILTIN: {
            unsigned args = vm_arg_count(operand);
            if (!args || count < args)
                return -1;
            vm->used -= args;
            vm->stack[vm->used] = vm_syscall(vm, operand, vm->stack + vm->used);
            ++vm->used;
            break;
        }
        default:
            return -1;
        }
    }
    return -1;
}

static int vm_start(const unsigned char *payload, int argc, char **argv)
{
    if (vm_word(payload) != VM_MAGIC)
        return -1;
    unsigned instructions = vm_word(payload + 4);
    unsigned shape = vm_word(payload + 8);
    unsigned global_slots = shape % 8192;
    unsigned literal_count = shape / 8192;
    unsigned entry = vm_word(payload + 12);
    if (instructions > VM_CODE_LIMIT || entry >= instructions ||
        global_slots > VM_GLOBAL_LIMIT || literal_count > VM_DATA_LIMIT)
        return -1;

    struct vm *vm = user_alloc(sizeof(*vm));
    if (!vm)
        return -1;
    vm->code = payload + VM_HEADER_BYTES;
    vm->instruction_count = instructions;
    vm->strings = 8 + global_slots * 8;
    vm->string_bytes = literal_count;
    vm->heap = vm->strings + literal_count;
    vm->frame = VM_MEMORY_BYTES;
    const unsigned char *text = vm->code + instructions * VM_INSTRUCTION_BYTES;
    for (unsigned i = 0; i < literal_count; ++i)
        vm->memory[vm->strings + i] = text[i];

    unsigned args = vm_word(vm->code + entry * VM_INSTRUCTION_BYTES + 4) % 256;
    if (args == 2) {
        long pointers = vm_alloc(vm, ((unsigned long)argc + 1) * 8);
        if (!pointers)
            return -1;
        for (int i = 0; i < argc; ++i) {
            unsigned long bytes = length(argv[i]) + 1;
            long string = vm_alloc(vm, bytes);
            if (!string)
                return -1;
            for (unsigned long j = 0; j < bytes; ++j)
                vm->memory[string + j] = argv[i][j];
            vm_store_long(vm->memory + pointers + i * 8, string);
        }
        vm->stack[vm->used++] = argc;
        vm->stack[vm->used++] = pointers;
    } else if (args != 0) {
        return -1;
    }
    if (!vm_enter(vm, entry))
        return -1;
    return vm_run(vm);
}

extern const unsigned char vm_payload[];

int main(int argc, char **argv)
{
    int status = vm_start(vm_payload, argc, argv);
    if (status < 0) {
        print("Program stopped on a bytecode error.\n");
        return 1;
    }
    return status;
}
