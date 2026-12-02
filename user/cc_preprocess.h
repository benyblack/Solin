#ifndef SOLIN_CC_PREPROCESS_H
#define SOLIN_CC_PREPROCESS_H

#ifdef SOLIN_ASSEMBLER_PREPROCESS
#define PP_TOOL "as: "
#else
#define PP_TOOL "cc: "
#endif

enum {
    PP_PATH = 192, PP_INCLUDE_DEPTH = 16, PP_BRANCH_DEPTH = 24,
    PP_MACRO_COUNT = 128, PP_MACRO_BYTES = 8192, PP_EXPANSION_DEPTH = 16,
    PP_MACRO_NAME = 0, PP_MACRO_LENGTH, PP_MACRO_VALUE, PP_MACRO_END,
    PP_MACRO_BUSY, PP_MACRO_FIELDS
};

static char *pp_output;
static long pp_capacity;
static long pp_length;
static char *pp_inputs;
static long *pp_macros;
static long pp_macro_count;
static char *pp_macro_data;
static long pp_macro_size;
static long pp_failed;

static long pp_length_of(const char *str)
{
    long bytes;
    bytes = 0;
    while (str[bytes])
        bytes = bytes + 1;
    return bytes;
}

static long pp_error(const char *message)
{
    if (!pp_failed) {
        console_write(PP_TOOL, 4);
        console_write(message, pp_length_of(message));
        console_write("\n", 1);
    }
    pp_failed = 1;
    return -1;
}

static long pp_letter(long byte)
{
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || byte == '_';
}

static long pp_digit(long byte)
{
    return byte >= '0' && byte <= '9';
}

static const char *pp_ident(const char *str, const char *end)
{
    while (str < end && (pp_letter(*str) || pp_digit(*str)))
        str = str + 1;
    return str;
}

static const char *pp_space(const char *str, const char *end)
{
    while (str < end && (*str == ' ' || *str == '\t' || *str == '\r'))
        str = str + 1;
    return str;
}

static long pp_equal(const char *str, long bytes, const char *name)
{
    long i;
    i = 0;
    while (i < bytes && str[i] == name[i])
        i = i + 1;
    return i == bytes && !name[i];
}

static void pp_copy(char *dest, const char *from, long size)
{
    long i;
    i = 0;
    while (i < size) {
        dest[i] = from[i];
        i = i + 1;
    }
}

static void pp_append(const char *str, long size)
{
    if (size > pp_capacity - pp_length) {
        pp_error("preprocessed source exceeds the compiler limit");
        return;
    }
    pp_copy(pp_output + pp_length, str, size);
    pp_length = pp_length + size;
}

static long *pp_macro(const char *name, long bytes)
{
    long i;
    long *macro;
    i = 0;
    while (i < pp_macro_count) {
        macro = pp_macros + i * PP_MACRO_FIELDS;
        if (macro[PP_MACRO_LENGTH] == bytes && pp_equal(name, bytes, (const char *)macro[PP_MACRO_NAME]))
            return macro;
        i = i + 1;
    }
    return 0;
}

static void pp_define(const char *name, const char *name_end, const char *end)
{
    const char *value;
    char *data;
    long *macro;
    long bytes;
    long name_size;
    if (name_end < end && *name_end == '(') {
        pp_error("function-like macros are unsupported");
        return;
    }
    value = pp_space(name_end, end);
    while (end > value && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
        end = end - 1;
    name_size = name_end - name;
    bytes = name_size + 2 + (end - value);
    if (pp_macro_count == PP_MACRO_COUNT || bytes > PP_MACRO_BYTES - pp_macro_size) {
        pp_error("too many macro definitions");
        return;
    }
    macro = pp_macro(name, name_size);
    if (macro) {
        if (macro[PP_MACRO_END] - macro[PP_MACRO_VALUE] == end - value &&
            pp_equal(value, end - value, (const char *)macro[PP_MACRO_VALUE]))
            return;
        pp_error("macro redefined");
        return;
    }
    macro = pp_macros + pp_macro_count * PP_MACRO_FIELDS;
    pp_macro_count = pp_macro_count + 1;
    data = pp_macro_data + pp_macro_size;
    pp_macro_size = pp_macro_size + bytes;
    macro[PP_MACRO_NAME] = (long)data;
    macro[PP_MACRO_LENGTH] = name_size;
    pp_copy(data, name, name_size);
    data[name_size] = 0;
    data = data + name_size + 1;
    macro[PP_MACRO_VALUE] = (long)data;
    macro[PP_MACRO_END] = (long)(data + (end - value));
    macro[PP_MACRO_BUSY] = 0;
    pp_copy(data, value, end - value);
    data[end - value] = 0;
}

static const char *pp_quote(const char *str, const char *end)
{
    long quote;
    quote = *str;
    str = str + 1;
    while (str < end) {
        if (*str == quote)
            return str + 1;
        if (*str == '\\' && str + 1 < end)
            str = str + 1;
        str = str + 1;
    }
    return end;
}

static void pp_expand(const char *str, const char *end, long depth)
{
    const char *stop;
    long *macro;
    if (depth == PP_EXPANSION_DEPTH) {
        pp_error("macro expansion nesting exceeds the compiler limit");
        return;
    }
    while (str < end && !pp_failed) {
        stop = str + 1;
        macro = 0;
        if (*str == '"' || *str == '\'')
            stop = pp_quote(str, end);
        else if (pp_letter(*str) || pp_digit(*str)) {
            stop = pp_ident(str, end);
            if (pp_letter(*str))
                macro = pp_macro(str, stop - str);
        }
        if (macro && !macro[PP_MACRO_BUSY]) {
            macro[PP_MACRO_BUSY] = 1;
            pp_append(" ", 1);
            pp_expand((const char *)macro[PP_MACRO_VALUE], (const char *)macro[PP_MACRO_END], depth + 1);
            pp_append(" ", 1);
            macro[PP_MACRO_BUSY] = 0;
        } else {
            pp_append(str, stop - str);
        }
        str = stop;
    }
}

static void pp_comments(char *file, long size)
{
    char *cursor;
    char *end;
    cursor = file;
    end = file + size;
    while (cursor < end) {
        if (*cursor == '"' || *cursor == '\'') {
            cursor = (char *)pp_quote(cursor, end);
        } else if (*cursor == '/' && cursor[1] == '/') {
            while (cursor < end && *cursor != '\n') {
                *cursor = ' ';
                cursor = cursor + 1;
            }
        } else if (*cursor == '/' && cursor[1] == '*') {
            *cursor = ' ';
            cursor[1] = ' ';
            cursor = cursor + 2;
            while (cursor < end && (*cursor != '*' || cursor[1] != '/')) {
                if (*cursor != '\n')
                    *cursor = ' ';
                cursor = cursor + 1;
            }
            if (cursor == end) {
                pp_error("unterminated comment");
                return;
            }
            *cursor = ' ';
            cursor[1] = ' ';
            cursor = cursor + 2;
        } else {
            cursor = cursor + 1;
        }
    }
}

static long pp_file(const char *path, long start, long depth);

static void pp_include(const char *path, const char *str, const char *end, long start, long depth)
{
    const char *name;
    char *target;
    long prefix;
    long i;
    long quote;
    if (str == end || (*str != '"' && *str != '<')) {
        pp_error("expected a header path after #include");
        return;
    }
    quote = *str == '<' ? '>' : '"';
    name = str + 1;
    str = name;
    while (str < end && *str != quote)
        str = str + 1;
    if (str == name || str == end || pp_space(str + 1, end) != end) {
        pp_error("invalid #include path");
        return;
    }
    target = pp_macro_data + PP_MACRO_BYTES + depth * PP_PATH;
    prefix = 0;
    if (*name != '/') {
        if (quote == '>') {
            pp_copy(target, "/include/", 9);
            prefix = 9;
        } else {
            i = 0;
            while (path[i]) {
                if (path[i] == '/')
                    prefix = i + 1;
                i = i + 1;
            }
            if (prefix < PP_PATH)
                pp_copy(target, path, prefix);
        }
    }
    if (prefix + (str - name) >= PP_PATH) {
        pp_error("#include path exceeds 191 bytes");
        return;
    }
    pp_copy(target + prefix, name, str - name);
    target[prefix + (str - name)] = 0;
    pp_file(target, start, depth + 1);
}

static long pp_file(const char *path, long start, long depth)
{
    char *file;
    char *branches;
    const char *str;
    const char *end;
    const char *command;
    const char *arg;
    const char *name_end;
    long size;
    long nesting;
    long active;
    long has_macro;
    long command_bytes;
    long ifndef;
    long i;
    if (depth == PP_INCLUDE_DEPTH)
        return pp_error("#include nesting exceeds the compiler limit");

    if (start > pp_capacity)
        return pp_error("active source files exceed the compiler limit");
    file = pp_inputs + start;
    size = file_read(path, file, pp_capacity - start);
    if (size < 0 || size > pp_capacity - start) {
        console_write(PP_TOOL, 4);
        console_write("cannot read ", 12);
        console_write(path, pp_length_of(path));
        console_write(" within the source limit\n", 25);
        pp_failed = 1;
        return -1;
    }
    i = 0;
    while (i < size) {
        if (!file[i])
            return pp_error("source contains a NUL byte");
        i = i + 1;
    }
    file[size] = 0;
    pp_comments(file, size);
    branches = pp_macro_data + PP_MACRO_BYTES + PP_INCLUDE_DEPTH * PP_PATH + depth * PP_BRANCH_DEPTH;
    nesting = 0;
    active = 1;
    while (*file && !pp_failed) {
        end = file;
        while (*end && *end != '\n')
            end = end + 1;
        str = pp_space(file, end);
        if (str < end && *str == '#') {
            command = pp_space(str + 1, end);
            arg = pp_ident(command, end);
            command_bytes = arg - command;
            arg = pp_space(arg, end);
            ifndef = pp_equal(command, command_bytes, "ifndef");
            if (ifndef || pp_equal(command, command_bytes, "ifdef")) {
                name_end = pp_ident(arg, end);
                if (nesting == PP_BRANCH_DEPTH || arg == name_end || !pp_letter(*arg) ||
                    pp_space(name_end, end) != end)
                    return pp_error("invalid or excessively nested conditional directive");
                has_macro = pp_macro(arg, name_end - arg) != 0;
                branches[nesting] = active + (has_macro != ifndef) * 2;
                active = active && has_macro != ifndef;
                nesting = nesting + 1;
            } else if (pp_equal(command, command_bytes, "else")) {
                if (!nesting || arg != end || branches[nesting - 1] >= 4)
                    return pp_error("unexpected #else");
                active = branches[nesting - 1] % 2 && branches[nesting - 1] < 2;
                branches[nesting - 1] = branches[nesting - 1] + 4;
            } else if (pp_equal(command, command_bytes, "endif")) {
                if (!nesting || arg != end)
                    return pp_error("unexpected #endif");
                nesting = nesting - 1;
                active = branches[nesting] % 2;
            } else if (active && pp_equal(command, command_bytes, "include")) {
                pp_include(path, arg, end, start + size + 1, depth);
            } else if (active && pp_equal(command, command_bytes, "define")) {
                name_end = pp_ident(arg, end);
                if (arg == name_end || !pp_letter(*arg))
                    return pp_error("expected a macro name after #define");
                pp_define(arg, name_end, end);
            } else if (active && command_bytes) {
                return pp_error("unsupported preprocessor directive");
            } else if (active && arg < end) {
                return pp_error("invalid preprocessor directive");
            }
        } else if (active) {
            pp_expand(file, end, 0);
        }
        pp_append("\n", 1);
        file = (char *)end;
        if (*file)
            file = file + 1;
    }
    if (!pp_failed && nesting)
        return pp_error("missing #endif");
    return pp_failed ? -1 : 0;
}

static long cc_preprocess(const char *path, char *output, long capacity)
{
    pp_output = output;
    pp_capacity = capacity;
    pp_length = 0;
    pp_macro_count = 0;
    pp_macro_size = 0;
    pp_failed = 0;
    pp_inputs = user_alloc(capacity + 1);
    pp_macros = user_alloc(PP_MACRO_COUNT * PP_MACRO_FIELDS * 8);
    pp_macro_data = user_alloc(PP_MACRO_BYTES + PP_INCLUDE_DEPTH * (PP_PATH + PP_BRANCH_DEPTH));
    if (!pp_inputs || !pp_macros || !pp_macro_data)
        return pp_error("out of memory preprocessing source");
#ifdef SOLIN_ASSEMBLER_PREPROCESS
    const char *assembly_flag = "__ASSEMBLER__ 1";
    pp_define(assembly_flag, assembly_flag + sizeof("__ASSEMBLER__") - 1,
              assembly_flag + sizeof("__ASSEMBLER__ 1") - 1);
#endif
    if (pp_file(path, 0, 0) < 0)
        return -1;
    pp_output[pp_length] = 0;
    return pp_length;
}

#endif
