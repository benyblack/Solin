/* Solin's bootstrap compiler. This file is also input to itself. */
long console_write(const char *text, unsigned long bytes);
long file_read(const char *path, void *buffer, unsigned long bytes);
long file_write(const char *path, const void *buffer, unsigned long bytes, unsigned long flags);
void *user_alloc(unsigned long bytes);

enum {
    VM_CONST = 1, VM_LOCAL, VM_LOAD8, VM_LOAD64, VM_STORE8, VM_STORE64,
    VM_DROP, VM_NEG, VM_NOT, VM_ADD, VM_SUB, VM_MUL, VM_DIV, VM_MOD,
    VM_EQ, VM_NE, VM_LT, VM_LE, VM_GT, VM_GE, VM_JUMP, VM_JZ, VM_CALL,
    VM_ENTER, VM_RET, VM_BUILTIN, VM_GLOBAL, VM_STRING, VM_CHAR,
    VM_WRITE = 0, VM_READ_FILE, VM_WRITE_FILE, VM_ALLOC, VM_READ,
    VM_FD_OPEN, VM_FD_READ, VM_FD_WRITE, VM_FD_CLOSE, VM_FD_ISATTY,
    VM_HEADER_BYTES = 16, VM_INSTRUCTION_BYTES = 8, VM_MAGIC = 1396916563,
    VM_CODE_LIMIT = 16384, VM_DATA_LIMIT = 32768, VM_GLOBAL_LIMIT = 4096,
    VM_MEMORY_BYTES = 786432
};

enum {
    TK_NUMBER = 256, TK_STRING, TK_NAME, TK_CHAR, TK_LONG, TK_VOID,
    TK_STATIC, TK_CONST, TK_UNSIGNED, TK_ENUM, TK_IF, TK_ELSE, TK_WHILE,
    TK_RETURN, TK_EQUAL, TK_UNEQUAL, TK_LE, TK_GE, TK_AND, TK_OR,
    TK_CONTINUE, TK_BREAK,
    TY_CHAR = 1, TY_LONG = 2, TY_VOID = 3, TY_POINTER = 4,
    S_KIND = 0, S_TYPE, S_VALUE, S_ARITY, S_PATCH, S_NAME, S_LENGTH, S_FIELDS,
    SY_GLOBAL = 1, SY_LOCAL, SY_CONST, SY_FUNCTION, SY_BUILTIN,
    SOURCE_LIMIT = 49152, SYMBOL_LIMIT = 1024, OUTPUT_LIMIT = 262144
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
            if (literal_count + 1 >= VM_DATA_LIMIT) {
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

static void put32(char *p, long value)
{
    p[0] = value % 256;
    value = value / 256;
    p[1] = value % 256;
    value = value / 256;
    p[2] = value % 256;
    p[3] = value / 256;
}

static long get32(const char *p)
{
    return (unsigned char)p[0] + (unsigned char)p[1] * 256 +
        (unsigned char)p[2] * 65536 + (long)(unsigned char)p[3] * 16777216;
}

static void patch(long place, long value)
{
    put32(code + place * VM_INSTRUCTION_BYTES + 4, value);
}

static long emit(long op, long value)
{
    long place;
    if (failed)
        return 0;
    if (code_count >= VM_CODE_LIMIT) {
        error("program is too large");
        return 0;
    }
    place = code_count;
    code_count = code_count + 1;
    put32(code + place * VM_INSTRUCTION_BYTES, op);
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
        emit(expr_type == TY_CHAR ? VM_LOAD8 : VM_LOAD64, 0);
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
        emit(VM_BUILTIN, entry[S_VALUE]);
    else if (entry[S_VALUE])
        emit(VM_CALL, entry[S_VALUE] - 1);
    else {
        /* Until the definition appears, operands link the calls to patch. */
        place = emit(VM_CALL, entry[S_PATCH]);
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
                emit(VM_CHAR, 0);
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
                emit(VM_NEG, 0);
            if (op == '!')
                emit(VM_NOT, 0);
            expr_type = TY_LONG;
        }
    } else if (token == TK_NUMBER) {
        emit(VM_CONST, number);
        expr_type = TY_LONG;
        expr_address = 0;
        next();
    } else if (token == TK_STRING) {
        emit(VM_STRING, number);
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
                emit(VM_CONST, entry[S_VALUE]);
                expr_address = 0;
            } else if (entry[S_KIND] == SY_LOCAL)
                emit(VM_LOCAL, entry[S_VALUE] * 8);
            else
                emit(VM_GLOBAL, entry[S_VALUE] * 8);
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
            emit(VM_CONST, width(type));
            emit(VM_MUL, 0);
        }
        emit(VM_ADD, 0);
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
        return VM_ADD;
    if (op == '-')
        return VM_SUB;
    if (op == '*')
        return VM_MUL;
    if (op == '/')
        return VM_DIV;
    if (op == '%')
        return VM_MOD;
    if (op == TK_EQUAL)
        return VM_EQ;
    if (op == TK_UNEQUAL)
        return VM_NE;
    if (op == '<')
        return VM_LT;
    if (op == '>')
        return VM_GT;
    if (op == TK_LE)
        return VM_LE;
    return VM_GE;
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
            emit(left == TY_CHAR ? VM_STORE8 : VM_STORE64, 0);
            expr_type = left;
        } else if (op == '?') {
            rval();
            place = emit(VM_JZ, 0);
            expression(1);
            rval();
            left = expr_type;
            expect(':', "expected ':' in conditional expression");
            end = emit(VM_JUMP, 0);
            patch(place, code_count);
            expression(rank);
            rval();
            patch(end, code_count);
            expr_type = left;
        } else if (op == TK_AND || op == TK_OR) {
            rval();
            if (op == TK_OR)
                emit(VM_NOT, 0);
            place = emit(VM_JZ, 0);
            expression(rank + 1);
            rval();
            emit(VM_NOT, 0);
            emit(VM_NOT, 0);
            end = emit(VM_JUMP, 0);
            patch(place, code_count);
            emit(VM_CONST, op == TK_OR);
            patch(end, code_count);
            expr_type = TY_LONG;
        } else {
            rval();
            expression(rank + 1);
            rval();
            bytes = width(left - TY_POINTER);
            if ((op == '+' || op == '-') && left > TY_POINTER && expr_type < TY_POINTER) {
                if (bytes != 1) {
                    emit(VM_CONST, bytes);
                    emit(VM_MUL, 0);
                }
                emit(arithmetic(op), 0);
                expr_type = left;
            } else if (op == '-' && left > TY_POINTER && expr_type == left) {
                emit(VM_SUB, 0);
                if (bytes != 1) {
                    emit(VM_CONST, bytes);
                    emit(VM_DIV, 0);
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
        place = emit(VM_JZ, 0);
        if (end == TK_WHILE) {
            saved_start = loop_start;
            saved_exits = loop_exits;
            loop_start = start + 1;
            loop_exits = 0;
            statement();
            emit(VM_JUMP, start);
            patch(place, code_count);
            while (loop_exits && !failed) {
                next_exit = get32(code + (loop_exits - 1) * VM_INSTRUCTION_BYTES + 4);
                patch(loop_exits - 1, code_count);
                loop_exits = next_exit;
            }
            loop_start = saved_start;
            loop_exits = saved_exits;
        } else {
            statement();
            if (token == TK_ELSE) {
                end = emit(VM_JUMP, 0);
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
            emit(VM_JUMP, loop_start - 1);
        else {
            place = emit(VM_JUMP, loop_exits);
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
                emit(VM_CHAR, 0);
        } else {
            emit(VM_CONST, 0);
        }
        expect(';', "expected ';' after return");
        emit(VM_RET, 0);
    } else if (token == ';') {
        next();
    } else {
        expression(1);
        rval();
        expect(';', "expected ';'");
        emit(VM_DROP, 0);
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
    original_count = symbol_count;
    local_slots = 0;
    next();
    if (token != ')') {
        arg = parse_type();
        if (arg != TY_VOID || token != ')') {
            declare(SY_LOCAL, arg, local_slots);
            local_slots = local_slots + 1;
            while (token == ',' && !failed) {
                next();
                arg = parse_type();
                declare(SY_LOCAL, arg, local_slots);
                local_slots = local_slots + 1;
            }
        }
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
    if (entry[S_KIND] == SY_BUILTIN || entry[S_VALUE]) {
        error("function already defined");
        return;
    }
    place = emit(VM_ENTER, 0);
    if (failed)
        return;
    entry[S_VALUE] = place + 1;
    fix = entry[S_PATCH];
    while (fix) {
        next_fix = get32(code + (fix - 1) * VM_INSTRUCTION_BYTES + 4);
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
            emit(VM_LOCAL, (local_slots - 1) * 8);
            expression(1);
            rval();
            emit(arg == TY_CHAR ? VM_STORE8 : VM_STORE64, 0);
            emit(VM_DROP, 0);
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
    emit(VM_CONST, 0);
    emit(VM_RET, 0);
    symbol_count = original_count;
}

static void top_level(void)
{
    long type;
    long *entry;
    const char *name;
    long count;
    if (token == TK_ENUM) {
        enum_values();
        return;
    }
    if (token == TK_STATIC)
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
        }
        function(entry, type);
    } else {
        if (entry || type == TY_VOID) {
            error("invalid global declaration");
            return;
        }
        if (global_slots == VM_GLOBAL_LIMIT) {
            error("too many global variables");
            return;
        }
        add(name, count, SY_GLOBAL, type, global_slots);
        global_slots = global_slots + 1;
        expect(';', "expected ';' after global declaration");
    }
}

static void builtin(const char *name, long type, long opcode, long arity)
{
    long *entry;
    entry = add(name, length(name), SY_BUILTIN, type, opcode);
    entry[S_ARITY] = arity;
}

static long compile(void)
{
    long *entry;
    long i;
    line = 1;
    cursor = source;
    builtin("console_write", TY_LONG, VM_WRITE, 2);
    builtin("file_read", TY_LONG, VM_READ_FILE, 3);
    builtin("file_write", TY_LONG, VM_WRITE_FILE, 4);
    builtin("user_alloc", TY_POINTER + TY_VOID, VM_ALLOC, 1);
    builtin("console_read", TY_LONG, VM_READ, 2);
    builtin("fd_open", TY_LONG, VM_FD_OPEN, 2);
    builtin("fd_read", TY_LONG, VM_FD_READ, 3);
    builtin("fd_write", TY_LONG, VM_FD_WRITE, 3);
    builtin("fd_close", TY_LONG, VM_FD_CLOSE, 1);
    builtin("fd_isatty", TY_LONG, VM_FD_ISATTY, 1);
    next();
    while (token && !failed)
        top_level();
    if (failed)
        return -1;
    i = 0;
    while (i < symbol_count) {
        entry = symbols + i * S_FIELDS;
        if (entry[S_KIND] == SY_FUNCTION && entry[S_PATCH] && !entry[S_VALUE]) {
            error("called function has no definition");
            return -1;
        }
        i = i + 1;
    }
    entry = find("main", 4);
    if (!entry || entry[S_KIND] != SY_FUNCTION || !entry[S_VALUE] ||
        (entry[S_ARITY] != 0 && entry[S_ARITY] != 2)) {
        error("define main with no parameters or with argc and argv");
        return -1;
    }
    return entry[S_VALUE] - 1;
}

static void copy(char *dst, const char *src, long size)
{
    long i;
    i = 0;
    while (i < size) {
        dst[i] = src[i];
        i = i + 1;
    }
}

static long make_elf(char *image, long size, long entry)
{
    long phoff;
    long offset;
    long bytes;
    long end;
    long payload;
    long program_bytes;
    char *segment;
    char *header;
    if (size < 120 || image[0] != 127 || image[1] != 'E' || image[2] != 'L' ||
        image[3] != 'F' || image[4] != 2 || image[5] != 1 || (unsigned char)image[18] != 183 ||
        image[54] != 56 || image[55] || image[56] != 1 || image[57])
        return -1;
    phoff = get32(image + 32);
    if (phoff < 64 || phoff > size - 56 || get32(image + 36))
        return -1;
    segment = image + phoff;
    offset = get32(segment + 8);
    bytes = get32(segment + 32);
    if (get32(segment) != 1 || get32(segment + 4) != 5 ||
        get32(segment + 16) != 0x40200000 || get32(segment + 20) ||
        get32(segment + 12) || get32(segment + 36) || get32(segment + 44) ||
        get32(segment + 40) != bytes || offset < phoff + 56 || offset > size ||
        bytes < VM_HEADER_BYTES || bytes > size - offset)
        return -1;
    /* Replace the empty header at the end of the runtime's load segment. */
    payload = offset + bytes - VM_HEADER_BYTES;
    header = image + payload;
    if (get32(header) || get32(header + 4) || get32(header + 8) || get32(header + 12))
        return -1;
    program_bytes = code_count * VM_INSTRUCTION_BYTES;
    end = payload + VM_HEADER_BYTES + program_bytes + literal_count;
    if (end > OUTPUT_LIMIT)
        return -1;
    put32(header, VM_MAGIC);
    put32(header + 4, code_count);
    put32(header + 8, literal_count * 8192 + global_slots);
    put32(header + 12, entry);
    copy(header + VM_HEADER_BYTES, code, program_bytes);
    copy(header + VM_HEADER_BYTES + program_bytes, literals, literal_count);
    put32(segment + 32, end - offset);
    put32(segment + 40, end - offset);
    put32(image + 40, 0);
    put32(image + 44, 0);
    put32(image + 58, 0);
    image[62] = 0;
    image[63] = 0;
    return end;
}

int main(int argc, char **argv)
{
    long size;
    long entry;
    long i;
    char *image;
    if (argc != 3) {
        print("Usage: cc INPUT.c OUTPUT\n");
        return 1;
    }
    source = user_alloc(SOURCE_LIMIT + 1);
    code = user_alloc(VM_CODE_LIMIT * VM_INSTRUCTION_BYTES);
    literals = user_alloc(VM_DATA_LIMIT);
    symbols = user_alloc(SYMBOL_LIMIT * S_FIELDS * 8);
    image = user_alloc(OUTPUT_LIMIT);
    if (!source || !code || !literals || !symbols || !image) {
        print("cc: out of memory\n");
        return 1;
    }
    size = file_read(argv[1], source, SOURCE_LIMIT);
    if (size < 0 || size > SOURCE_LIMIT) {
        print("cc: cannot read source or source exceeds 48 KiB\n");
        return 1;
    }
    source[size] = 0;
    i = 0;
    while (i < size) {
        if (!source[i]) {
            print("cc: source contains a NUL byte\n");
            return 1;
        }
        i = i + 1;
    }
    entry = compile();
    if (entry < 0)
        return 1;
    size = file_read("/bin/ccvm", image, OUTPUT_LIMIT);
    if (size < 0 || size > OUTPUT_LIMIT) {
        print("cc: cannot read /bin/ccvm\n");
        return 1;
    }
    size = make_elf(image, size, entry);
    if (size < 0) {
        print("cc: invalid runtime template or output too large\n");
        return 1;
    }
    if (file_write(argv[2], image, size, 1) != size) {
        print("cc: cannot write executable\n");
        return 1;
    }
    return 0;
}
