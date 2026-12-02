/* Solin's bootstrap compiler. This file is also input to itself. */
long console_write(const char *text, unsigned long bytes);
long file_read(const char *path, void *buffer, unsigned long bytes);
long file_write(const char *path, const void *buffer, unsigned long bytes, unsigned long flags);
void *user_alloc(unsigned long bytes);
long process_spawn(const char *path, unsigned argc, char **argv, const void *options);
long process_wait(unsigned long pid, void *status, unsigned flags);

#include "cc_preprocess.h"
#include "cc_object.h"
#include "cc_exec.h"
#include "cc_spawn.h"

enum {
    IR_CONST = 1, IR_LOCAL, IR_LOAD8, IR_LOAD64, IR_STORE8, IR_STORE64,
    IR_DROP, IR_NEG, IR_NOT, IR_ADD, IR_SUB, IR_MUL, IR_DIV, IR_MOD,
    IR_EQ, IR_NE, IR_LT, IR_LE, IR_GT, IR_GE, IR_JUMP, IR_JZ, IR_CALL,
    IR_ENTER, IR_RET, IR_SYSCALL, IR_GLOBAL, IR_STRING, IR_CHAR,
    IR_EXTERNAL_CALL,
    IR_CODE_LIMIT = 16384, IR_DATA_LIMIT = 32768, IR_GLOBAL_LIMIT = 4096,
    IR_BYTES = 5
};

enum {
    TK_NUMBER = 256, TK_STRING, TK_NAME, TK_CHAR, TK_LONG, TK_VOID,
    TK_STATIC, TK_CONST, TK_UNSIGNED, TK_ENUM, TK_IF, TK_ELSE, TK_WHILE,
    TK_RETURN, TK_EQUAL, TK_UNEQUAL, TK_LE, TK_GE, TK_AND, TK_OR,
    TK_CONTINUE, TK_BREAK, TK_EXTERN,
    TY_CHAR = 1, TY_LONG = 2, TY_VOID = 3, TY_POINTER = 4,
    S_KIND = 0, S_TYPE, S_VALUE, S_ARITY, S_PATCH, S_NAME, S_LENGTH, S_STATIC, S_OBJECT, S_FIELDS,
    SY_GLOBAL = 1, SY_LOCAL, SY_CONST, SY_FUNCTION, SY_BUILTIN, SY_EXTERNAL_DATA,
    SOURCE_LIMIT = 98304, SYMBOL_LIMIT = 1024, NATIVE_TEXT_LIMIT = 262144
};

static char *source;
static char *cursor;
static char *word;
static long line;
static long word_length;
static long token;
static long number;
static long failed;
static char *code;
static long code_count;
static char *literals;
static long literal_count;
static long *symbols;
static long symbol_count;
static long global_slots;
static long local_slots;
static long expr_type;
static long expr_address;
static long loop_start;
static long loop_exits;
static long parse_depth;
static long return_type;

static long length(const char *str)
{
    long count;
    count = 0;
    while (str[count])
        count = count + 1;
    return count;
}

static void print(const char *str)
{
    console_write(str, length(str));
}

static void print_line(long value)
{
    char *digit;
    digit = &"0123456789"[value % 10];
    if (value >= 10)
        print_line(value / 10);
    console_write(digit, 1);
}

static void error(const char *message)
{
    if (!failed) {
        print("cc:");
        print_line(line);
        print(": ");
        print(message);
        print("\n");
    }
    failed = 1;
}

static long same(const char *left, long count, const char *right, long size)
{
    long i;
    if (count != size)
        return 0;
    i = 0;
    while (i < count && left[i] == right[i])
        i = i + 1;
    return i == count;
}

static long keyword(const char *name)
{
    return same(word, word_length, name, length(name));
}

static long letter(long byte)
{
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || byte == '_';
}

static long digit_value(long byte)
{
    if (byte >= '0' && byte <= '9')
        return byte - '0';
    if (byte >= 'a' && byte <= 'f')
        return byte - 'a' + 10;
    if (byte >= 'A' && byte <= 'F')
        return byte - 'A' + 10;
    return 99;
}

static long escaped(void)
{
    long byte;
    byte = *cursor;
    if (!byte || byte == '\n') {
        error("unterminated literal");
        return 0;
    }
    cursor = cursor + 1;
    if (byte != '\\')
        return byte;
    byte = *cursor;
    if (!byte || byte == '\n') {
        error("unterminated escape");
        return 0;
    }
    cursor = cursor + 1;
    if (byte == 'n')
        return '\n';
    if (byte == 'r')
        return '\r';
    if (byte == 't')
        return '\t';
    if (byte == '0')
        return 0;
    if (byte != '\\' && byte != '\'' && byte != '"')
        error("unsupported escape");
    return byte;
}

static void next(void)
{
    long byte;
    long base;
    long digit;
    if (failed) {
        token = 0;
        return;
    }
    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n' || *cursor == '/') {
        if (*cursor == '\n')
            line = line + 1;
        if (*cursor == '/') {
            if (cursor[1] == '/') {
                cursor = cursor + 2;
                while (*cursor && *cursor != '\n')
                    cursor = cursor + 1;
                continue;
            }
            if (cursor[1] != '*')
                break;
            cursor = cursor + 2;
            while (*cursor && (*cursor != '*' || cursor[1] != '/')) {
                if (*cursor == '\n')
                    line = line + 1;
                cursor = cursor + 1;
            }
            if (!*cursor) {
                error("unterminated comment");
                token = 0;
                return;
            }
            cursor = cursor + 2;
            continue;
        }
        cursor = cursor + 1;
    }

    word = cursor;
    byte = *cursor;
    token = byte;
    if (!byte)
        return;
    cursor = cursor + 1;
    if (letter(byte)) {
        while (letter(*cursor) || digit_value(*cursor) < 10)
            cursor = cursor + 1;
        word_length = cursor - word;
        token = TK_NAME;
        if (keyword("char"))
            token = TK_CHAR;
        else if (keyword("long") || keyword("int"))
            token = TK_LONG;
        else if (keyword("void"))
            token = TK_VOID;
        else if (keyword("static"))
            token = TK_STATIC;
        else if (keyword("extern"))
            token = TK_EXTERN;
        else if (keyword("const"))
            token = TK_CONST;
        else if (keyword("unsigned"))
            token = TK_UNSIGNED;
        else if (keyword("enum"))
            token = TK_ENUM;
        else if (keyword("if"))
            token = TK_IF;
        else if (keyword("else"))
            token = TK_ELSE;
        else if (keyword("while"))
            token = TK_WHILE;
        else if (keyword("return"))
            token = TK_RETURN;
        else if (keyword("continue"))
            token = TK_CONTINUE;
        else if (keyword("break"))
            token = TK_BREAK;
        return;
    }
    if (digit_value(byte) < 10) {
        base = 10;
        number = digit_value(byte);
        if (byte == '0' && (*cursor == 'x' || *cursor == 'X')) {
            base = 16;
            cursor = cursor + 1;
            if (digit_value(*cursor) >= base)
                error("expected hexadecimal digit");
        } else if (byte == '0') {
            base = 8;
        }
        digit = digit_value(*cursor);
        while (digit < base && !failed) {
            number = number * base + digit;
            if (number > 2147483647)
                error("integer literal exceeds 2147483647");
            cursor = cursor + 1;
            digit = digit_value(*cursor);
        }
        if (digit < 10)
            error("invalid digit in integer");
        token = TK_NUMBER;
        return;
    }
    if (byte == '\'') {
        token = TK_NUMBER;
        number = escaped();
        if (*cursor != '\'')
            error("expected closing single quote");
        else
            cursor = cursor + 1;
        return;
    }
    if (byte == '"') {
        token = TK_STRING;
        number = literal_count;
        while (*cursor != '"' && !failed) {
            if (literal_count + 1 >= IR_DATA_LIMIT) {
                error("too much string data");
                break;
            }
            byte = escaped();
            literals[literal_count] = byte;
            literal_count = literal_count + 1;
        }
        if (!failed) {
            cursor = cursor + 1;
            literals[literal_count] = 0;
            literal_count = literal_count + 1;
        }
        return;
    }
    if (*cursor == '=') {
        if (byte == '=')
            token = TK_EQUAL;
        else if (byte == '!')
            token = TK_UNEQUAL;
        else if (byte == '<')
            token = TK_LE;
        else if (byte == '>')
            token = TK_GE;
    }
    if (byte == '&' && *cursor == '&')
        token = TK_AND;
    if (byte == '|' && *cursor == '|')
        token = TK_OR;
    if (token != byte)
        cursor = cursor + 1;
}

static void expect(long expected, const char *message)
{
    if (token == expected)
        next();
    else
        error(message);
}

static long *find(const char *name, long count)
{
    long index;
    long *entry;
    index = symbol_count;
    while (index) {
        index = index - 1;
        entry = symbols + index * S_FIELDS;
        if (same(name, count, (const char *)entry[S_NAME], entry[S_LENGTH]))
            return entry;
    }
    return 0;
}

static long *add(const char *name, long count, long kind, long type, long val)
{
    long *entry;
    if (symbol_count >= SYMBOL_LIMIT) {
        error("too many names");
        return symbols;
    }
    entry = symbols + symbol_count * S_FIELDS;
    symbol_count = symbol_count + 1;
    entry[S_NAME] = (long)name;
    entry[S_LENGTH] = count;
    entry[S_KIND] = kind;
    entry[S_TYPE] = type;
    entry[S_VALUE] = val;
    entry[S_ARITY] = 0;
    entry[S_PATCH] = 0;
    entry[S_STATIC] = 0;
    entry[S_OBJECT] = -1;
    return entry;
}

static long *declare(long kind, long type, long val)
{
    long *entry;
    if (token != TK_NAME) {
        error("expected a name");
        return symbols;
    }
    entry = find(word, word_length);
    if (entry && (kind != SY_LOCAL || entry[S_KIND] == SY_LOCAL)) {
        error("name already declared");
        return symbols;
    }
    entry = add(word, word_length, kind, type, val);
    next();
    return entry;
}

static void write_word(char *out, long value)
{
    out[0] = value % 256;
    out[1] = value / 256 % 256;
    out[2] = value / 65536 % 256;
    out[3] = value / 16777216;
}

static long operand(long place)
{
    const char *bytes;
    bytes = code + place * IR_BYTES + 1;
    return (unsigned char)bytes[0] + (unsigned char)bytes[1] * 256 +
        (unsigned char)bytes[2] * 65536 + (long)(unsigned char)bytes[3] * 16777216;
}

static void patch(long place, long value)
{
    write_word(code + place * IR_BYTES + 1, value);
}

static long emit(long op, long value)
{
    long place;
    if (failed)
        return 0;
    if (code_count >= IR_CODE_LIMIT) {
        error("program is too large");
        return 0;
    }
    place = code_count;
    code_count = code_count + 1;
    code[place * IR_BYTES] = op;
    patch(place, value);
    return place;
}

static long is_type(void)
{
    return token == TK_CONST || token == TK_UNSIGNED || token == TK_CHAR ||
        token == TK_LONG || token == TK_VOID;
}

static long parse_type(void)
{
    long type;
    long had_unsigned;
    had_unsigned = 0;
    while (token == TK_CONST || token == TK_UNSIGNED) {
        if (token == TK_UNSIGNED)
            had_unsigned = 1;
        next();
    }
    type = TY_LONG;
    if (token == TK_CHAR || token == TK_VOID || token == TK_LONG) {
        if (token == TK_CHAR)
            type = TY_CHAR;
        if (token == TK_VOID)
            type = TY_VOID;
        next();
    } else if (!had_unsigned) {
        error("expected a type");
    }
    while (token == '*') {
        type = type + TY_POINTER;
        next();
    }
    return type;
}

static long width(long type)
{
    if (type == TY_CHAR)
        return 1;
    return 8;
}

static void rval(void)
{
    if (expr_address)
        emit(expr_type == TY_CHAR ? IR_LOAD8 : IR_LOAD64, 0);
    expr_address = 0;
}

static long enter_parse(void)
{
    if (failed)
        return 0;
    if (parse_depth == 64) {
        error("syntax nesting exceeds 64 levels");
        return 0;
    }
    parse_depth = parse_depth + 1;
    return 1;
}

static void expression(long minimum);

static void call(long *entry)
{
    long args;
    long place;
    next();
    args = 0;
    if (token != ')') {
        expression(1);
        rval();
        args = 1;
        while (token == ',' && !failed) {
            next();
            expression(1);
            rval();
            args = args + 1;
        }
    }
    expect(')', "expected ')' after arguments");
    if (args != entry[S_ARITY])
        error("wrong number of arguments");
    if (entry[S_KIND] == SY_BUILTIN)
        emit(IR_SYSCALL, entry[S_VALUE] * 256 + args);
    else if (entry[S_VALUE])
        emit(IR_CALL, entry[S_VALUE] - 1);
    else {
        /* Until the definition appears, operands link the calls to patch. */
        place = emit(IR_CALL, entry[S_PATCH]);
        if (!failed)
            entry[S_PATCH] = place + 1;
    }
    expr_type = entry[S_TYPE];
    expr_address = 0;
}

static void unary(void)
{
    long type;
    long *entry;
    long op;
    if (!enter_parse())
        return;
    if (token == '(') {
        next();
        if (is_type()) {
            type = parse_type();
            expect(')', "expected ')' after cast");
            unary();
            rval();
            if (type == TY_CHAR)
                emit(IR_CHAR, 0);
            expr_type = type;
        } else {
            expression(1);
            expect(')', "expected ')'");
        }
    } else if (token == '*' || token == '&' || token == '-' || token == '+' || token == '!') {
        op = token;
        next();
        unary();
        if (op == '*') {
            rval();
            if (expr_type <= TY_POINTER || expr_type == TY_POINTER + TY_VOID)
                error("dereference requires a pointer");
            expr_type = expr_type - TY_POINTER;
            expr_address = 1;
        } else if (op == '&') {
            if (!expr_address)
                error("address requires a variable");
            expr_type = expr_type + TY_POINTER;
            expr_address = 0;
        } else {
            rval();
            if (op == '-')
                emit(IR_NEG, 0);
            if (op == '!')
                emit(IR_NOT, 0);
            expr_type = TY_LONG;
        }
    } else if (token == TK_NUMBER) {
        emit(IR_CONST, number);
        expr_type = TY_LONG;
        expr_address = 0;
        next();
    } else if (token == TK_STRING) {
        emit(IR_STRING, number);
        expr_type = TY_POINTER + TY_CHAR;
        expr_address = 0;
        next();
    } else if (token == TK_NAME) {
        entry = find(word, word_length);
        if (!entry) {
            error("unknown name");
            parse_depth = parse_depth - 1;
            return;
        }
        next();
        if (entry[S_KIND] == SY_FUNCTION || entry[S_KIND] == SY_BUILTIN) {
            if (token != '(') {
                error("expected function call");
                parse_depth = parse_depth - 1;
                return;
            }
            call(entry);
        } else {
            expr_type = entry[S_TYPE];
            expr_address = 1;
            if (entry[S_KIND] == SY_CONST) {
                emit(IR_CONST, entry[S_VALUE]);
                expr_address = 0;
            } else if (entry[S_KIND] == SY_LOCAL) {
                emit(IR_LOCAL, entry[S_VALUE] * 8);
            } else {
                if (entry[S_KIND] == SY_EXTERNAL_DATA)
                    entry[S_PATCH] = 1;
                emit(IR_GLOBAL, (entry - symbols) / S_FIELDS);
            }
        }
    } else {
        error("expected an expression");
    }

    while (token == '[' && !failed) {
        rval();
        type = expr_type - TY_POINTER;
        if (type <= 0 || type == TY_VOID)
            error("subscript requires a pointer");
        next();
        expression(1);
        rval();
        expect(']', "expected ']'");
        if (width(type) != 1) {
            emit(IR_CONST, width(type));
            emit(IR_MUL, 0);
        }
        emit(IR_ADD, 0);
        expr_type = type;
        expr_address = 1;
    }
    parse_depth = parse_depth - 1;
}

static long precedence(long op)
{
    if (op == '=')
        return 1;
    if (op == '?')
        return 2;
    if (op == TK_OR)
        return 3;
    if (op == TK_AND)
        return 4;
    if (op == TK_EQUAL || op == TK_UNEQUAL)
        return 5;
    if (op == '<' || op == '>' || op == TK_LE || op == TK_GE)
        return 6;
    if (op == '+' || op == '-')
        return 7;
    if (op == '*' || op == '/' || op == '%')
        return 8;
    return 0;
}

static long arithmetic(long op)
{
    if (op == '+')
        return IR_ADD;
    if (op == '-')
        return IR_SUB;
    if (op == '*')
        return IR_MUL;
    if (op == '/')
        return IR_DIV;
    if (op == '%')
        return IR_MOD;
    if (op == TK_EQUAL)
        return IR_EQ;
    if (op == TK_UNEQUAL)
        return IR_NE;
    if (op == '<')
        return IR_LT;
    if (op == '>')
        return IR_GT;
    if (op == TK_LE)
        return IR_LE;
    return IR_GE;
}

static void expression(long minimum)
{
    long op;
    long rank;
    long left;
    long place;
    long end;
    long bytes;
    if (!enter_parse())
        return;
    unary();
    rank = precedence(token);
    while (rank >= minimum && !failed) {
        op = token;
        left = expr_type;
        next();
        if (op == '=') {
            if (!expr_address)
                error("assignment needs a variable");
            expression(rank);
            rval();
            emit(left == TY_CHAR ? IR_STORE8 : IR_STORE64, 0);
            expr_type = left;
        } else if (op == '?') {
            rval();
            place = emit(IR_JZ, 0);
            expression(1);
            rval();
            left = expr_type;
            expect(':', "expected ':' in conditional expression");
            end = emit(IR_JUMP, 0);
            patch(place, code_count);
            expression(rank);
            rval();
            patch(end, code_count);
            expr_type = left;
        } else if (op == TK_AND || op == TK_OR) {
            rval();
            if (op == TK_OR)
                emit(IR_NOT, 0);
            place = emit(IR_JZ, 0);
            expression(rank + 1);
            rval();
            emit(IR_NOT, 0);
            emit(IR_NOT, 0);
            end = emit(IR_JUMP, 0);
            patch(place, code_count);
            emit(IR_CONST, op == TK_OR);
            patch(end, code_count);
            expr_type = TY_LONG;
        } else {
            rval();
            expression(rank + 1);
            rval();
            bytes = width(left - TY_POINTER);
            if ((op == '+' || op == '-') && left > TY_POINTER && expr_type < TY_POINTER) {
                if (bytes != 1) {
                    emit(IR_CONST, bytes);
                    emit(IR_MUL, 0);
                }
                emit(arithmetic(op), 0);
                expr_type = left;
            } else if (op == '-' && left > TY_POINTER && expr_type == left) {
                emit(IR_SUB, 0);
                if (bytes != 1) {
                    emit(IR_CONST, bytes);
                    emit(IR_DIV, 0);
                }
                expr_type = TY_LONG;
            } else {
                if ((op == '+' || op == '-') && (left > TY_POINTER || expr_type > TY_POINTER))
                    error("unsupported pointer arithmetic");
                emit(arithmetic(op), 0);
                expr_type = TY_LONG;
            }
        }
        expr_address = 0;
        rank = precedence(token);
    }
    parse_depth = parse_depth - 1;
}

static void statement(void)
{
    long start;
    long place;
    long end;
    long saved_start;
    long saved_exits;
    long next_exit;
    if (!enter_parse())
        return;
    if (token == '{') {
        next();
        while (token && token != '}' && !failed)
            statement();
        expect('}', "expected '}'");
    } else if (token == TK_IF || token == TK_WHILE) {
        start = code_count;
        end = token;
        next();
        expect('(', "expected '(' after if or while");
        expression(1);
        rval();
        expect(')', "expected ')'");
        place = emit(IR_JZ, 0);
        if (end == TK_WHILE) {
            saved_start = loop_start;
            saved_exits = loop_exits;
            loop_start = start + 1;
            loop_exits = 0;
            statement();
            emit(IR_JUMP, start);
            patch(place, code_count);
            while (loop_exits && !failed) {
                next_exit = operand(loop_exits - 1);
                patch(loop_exits - 1, code_count);
                loop_exits = next_exit;
            }
            loop_start = saved_start;
            loop_exits = saved_exits;
        } else {
            statement();
            if (token == TK_ELSE) {
                end = emit(IR_JUMP, 0);
                patch(place, code_count);
                next();
                statement();
                patch(end, code_count);
            } else {
                patch(place, code_count);
            }
        }
    } else if (token == TK_BREAK || token == TK_CONTINUE) {
        if (!loop_start) {
            error("break or continue outside a loop");
            parse_depth = parse_depth - 1;
            return;
        }
        if (token == TK_CONTINUE)
            emit(IR_JUMP, loop_start - 1);
        else {
            place = emit(IR_JUMP, loop_exits);
            if (!failed)
                loop_exits = place + 1;
        }
        next();
        expect(';', "expected ';' after break or continue");
    } else if (token == TK_RETURN) {
        next();
        if (token != ';') {
            expression(1);
            rval();
            if (return_type == TY_CHAR)
                emit(IR_CHAR, 0);
        } else {
            emit(IR_CONST, 0);
        }
        expect(';', "expected ';' after return");
        emit(IR_RET, 0);
    } else if (token == ';') {
        next();
    } else {
        expression(1);
        rval();
        expect(';', "expected ';'");
        emit(IR_DROP, 0);
    }
    parse_depth = parse_depth - 1;
}

static void enum_values(void)
{
    long value;
    long *entry;
    next();
    expect('{', "expected '{' after enum");
    value = 0;
    while (token == TK_NAME && !failed) {
        entry = declare(SY_CONST, TY_LONG, value);
        if (token == '=') {
            next();
            if (token != TK_NUMBER) {
                error("expected integer after '=' in enum");
                return;
            }
            value = number;
            entry[S_VALUE] = value;
            next();
        }
        value = value + 1;
        if (token != ',')
            break;
        next();
    }
    expect('}', "expected '}' after enum");
    expect(';', "expected ';' after enum");
}

static void function(long *entry, long type)
{
    long original_count;
    long arity;
    long arg;
    long place;
    long fix;
    long next_fix;
    long unnamed;
    original_count = symbol_count;
    local_slots = 0;
    unnamed = 0;
    next();
    while (token != ')' && !failed) {
        arg = parse_type();
        if (arg == TY_VOID && !local_slots && token == ')')
            break;
        if (token == TK_NAME)
            declare(SY_LOCAL, arg, local_slots);
        else
            unnamed = 1;
        local_slots = local_slots + 1;
        if (token != ',')
            break;
        next();
        if (token == ')')
            error("expected a parameter after ','");
    }
    expect(')', "expected ')' after parameters");
    arity = local_slots;
    if (arity > 255 || (entry[S_ARITY] >= 0 && (entry[S_ARITY] != arity || entry[S_TYPE] != type))) {
        error("inconsistent function declaration");
        return;
    }
    entry[S_ARITY] = arity;
    if (token == ';') {
        symbol_count = original_count;
        next();
        return;
    }
    if (unnamed) {
        error("expected parameter name in function definition");
        return;
    }
    if (entry[S_KIND] == SY_BUILTIN || entry[S_VALUE]) {
        error("function already defined");
        return;
    }
    place = emit(IR_ENTER, 0);
    if (failed)
        return;
    entry[S_VALUE] = place + 1;
    fix = entry[S_PATCH];
    while (fix) {
        next_fix = operand(fix - 1);
        patch(fix - 1, place);
        fix = next_fix;
    }
    expect('{', "expected function body");
    while (is_type() && !failed) {
        arg = parse_type();
        declare(SY_LOCAL, arg, local_slots);
        local_slots = local_slots + 1;
        if (token == '=') {
            next();
            emit(IR_LOCAL, (local_slots - 1) * 8);
            expression(1);
            rval();
            emit(arg == TY_CHAR ? IR_STORE8 : IR_STORE64, 0);
            emit(IR_DROP, 0);
        }
        expect(';', "expected ';' after local declaration");
    }
    if (local_slots > 255)
        error("too many local variables");
    patch(place, local_slots * 256 + arity);
    return_type = type;
    while (token && token != '}' && !failed)
        statement();
    expect('}', "expected '}' after function body");
    emit(IR_CONST, 0);
    emit(IR_RET, 0);
    symbol_count = original_count;
}

static void top_level(void)
{
    long type;
    long *entry;
    const char *name;
    long count;
    long storage;
    if (token == TK_ENUM) {
        enum_values();
        return;
    }
    storage = token;
    if (token == TK_STATIC || token == TK_EXTERN)
        next();
    type = parse_type();
    if (token != TK_NAME) {
        error("expected declaration");
        return;
    }
    name = word;
    count = word_length;
    entry = find(name, count);
    next();
    if (token == '(') {
        if (entry && entry[S_KIND] != SY_FUNCTION && entry[S_KIND] != SY_BUILTIN) {
            error("name already declared");
            return;
        }
        if (!entry) {
            entry = add(name, count, SY_FUNCTION, type, 0);
            entry[S_ARITY] = -1;
            entry[S_STATIC] = storage == TK_STATIC;
        } else if (storage == TK_STATIC && !entry[S_STATIC]) {
            error("static declaration follows external declaration");
            return;
        }
        function(entry, type);
        return;
    }
    if (type == TY_VOID ||
        (entry && (entry[S_TYPE] != type ||
         (entry[S_KIND] != SY_EXTERNAL_DATA &&
          (entry[S_KIND] != SY_GLOBAL || storage != TK_EXTERN))))) {
        error("invalid global declaration");
        return;
    }
    if (storage == TK_EXTERN) {
        if (!entry)
            add(name, count, SY_EXTERNAL_DATA, type, 0);
    } else {
        if (global_slots == IR_GLOBAL_LIMIT) {
            error("too many global variables");
            return;
        }
        if (entry && storage == TK_STATIC) {
            error("static declaration follows external declaration");
            return;
        }
        if (!entry)
            entry = add(name, count, SY_GLOBAL, type, global_slots);
        entry[S_KIND] = SY_GLOBAL;
        entry[S_VALUE] = global_slots;
        entry[S_STATIC] = storage == TK_STATIC;
        global_slots = global_slots + 1;
    }
    expect(';', "expected ';' after global declaration");
}

static void builtin(const char *name, long type, long opcode, long arity)
{
    long *entry;
    entry = add(name, length(name), SY_BUILTIN, type, opcode);
    entry[S_ARITY] = arity;
}

static long compile(long object_only)
{
    long *entry;
    long i;
    long fix;
    long next_fix;
    line = 1;
    cursor = source;
    /* Solin syscall numbers from include/user_abi.h and its ABI headers. */
    builtin("console_write", TY_LONG, 1, 2);
    builtin("file_read", TY_LONG, 4, 3);
    builtin("file_write", TY_LONG, 5, 4);
    builtin("console_read", TY_LONG, 7, 2);
    builtin("user_alloc", TY_POINTER + TY_VOID, 9, 1);
    builtin("fd_open", TY_LONG, 10, 2);
    builtin("fd_read", TY_LONG, 11, 3);
    builtin("fd_write", TY_LONG, 12, 3);
    builtin("fd_close", TY_LONG, 13, 1);
    builtin("fd_isatty", TY_LONG, 15, 1);
    builtin("process_spawn", TY_LONG, 16, 4);
    builtin("process_wait", TY_LONG, 17, 3);
    builtin("file_rename", TY_LONG, 30, 2);
    builtin("file_check", TY_LONG, 31, 0);
    next();
    while (token && !failed)
        top_level();
    if (failed)
        return 0;
    i = 0;
    while (i < symbol_count) {
        entry = symbols + i * S_FIELDS;
        if (entry[S_KIND] == SY_FUNCTION && entry[S_PATCH] && !entry[S_VALUE]) {
            if (!object_only || entry[S_STATIC]) {
                error("called function has no definition");
                return 0;
            }
            fix = entry[S_PATCH];
            while (fix) {
                next_fix = operand(fix - 1);
                code[(fix - 1) * IR_BYTES] = IR_EXTERNAL_CALL;
                patch(fix - 1, i);
                fix = next_fix;
            }
        }
        i = i + 1;
    }
    if (object_only)
        return 1;
    entry = find("main", 4);
    if (!entry || entry[S_KIND] != SY_FUNCTION || !entry[S_VALUE] || entry[S_STATIC] ||
        (entry[S_ARITY] != 0 && entry[S_ARITY] != 2)) {
        error("define main with no parameters or with argc and argv");
        return 0;
    }
    return 1;
}

#include "cc_native.h"

static long pack_compiled(char *image, long size)
{
    return pack_object(image, size, native_text, native_bytes, literals,
        literal_count, global_slots * 8, native_symbols, native_symbol_count,
        native_relocs, native_reloc_count);
}

int main(int argc, char **argv)
{
    long size;
    long object_only;
    long user_mode;
    long pid;
    long status;
    void *options;
    const char *input;
    const char *output;
    char *object;
    user_mode = argc > 1 && same(argv[1], length(argv[1]), "--user", 6);
    if (user_mode || (argc > 1 && same(argv[1], length(argv[1]), "--kernel", 8))) {
        status = 0;
        options = 0;
        if (user_mode) {
            options = job_options();
            if (!options) {
                print("cc: out of memory\n");
                return 1;
            }
        }
        pid = process_spawn("/bin/kcc", argc - 1, argv + 1, options);
        if (pid <= 0 || process_wait(pid, &status, 0) != pid) {
            print("cc: cannot run freestanding C compiler\n");
            return 1;
        }
        return status != 0;
    }
    object_only = argc > 1 && same(argv[1], length(argv[1]), "-c", 2);
    if (!object_only && argc == 3) {
        input = argv[1];
        output = argv[2];
    } else if (object_only && argc == 4) {
        input = argv[2];
        output = argv[3];
    } else if (object_only && argc == 5 && same(argv[3], length(argv[3]), "-o", 2)) {
        input = argv[2];
        output = argv[4];
    } else {
        print("Usage: cc INPUT.c OUTPUT, cc -c INPUT.c [-o] OUTPUT.o,\n");
        print("       cc --user [-c] INPUT.c -o OUTPUT, or cc --kernel -c INPUT.c -o OUTPUT.o\n");
        return 1;
    }

    source = user_alloc(SOURCE_LIMIT + 1);
    code = user_alloc(IR_CODE_LIMIT * IR_BYTES);
    literals = user_alloc(IR_DATA_LIMIT);
    symbols = user_alloc(SYMBOL_LIMIT * S_FIELDS * 8);
    if (!source || !code || !literals || !symbols) {
        print("cc: out of memory\n");
        return 1;
    }
    size = cc_preprocess(input, source, SOURCE_LIMIT);
    if (size < 0)
        return 1;
    source[size] = 0;
    if (!compile(object_only))
        return 1;
    if (!generate_native(object_only)) {
        if (!failed)
            print("cc: out of memory\n");
        return 1;
    }

    if (!object_only) {
        if (file_write(output, native_image, native_image_bytes, 1) != native_image_bytes) {
            print("cc: cannot write executable\n");
            return 1;
        }
        return 0;
    }

    size = pack_compiled(0, 0);
    if (size < 0) {
        print("cc: object is too large\n");
        return 1;
    }
    object = user_alloc(size);
    if (!object) {
        print("cc: out of memory\n");
        return 1;
    }
    if (pack_compiled(object, size) != size) {
        print("cc: cannot assemble object\n");
        return 1;
    }
    if (file_write(output, object, size, 0) != size) {
        print("cc: cannot write object\n");
        return 1;
    }
    return 0;
}
