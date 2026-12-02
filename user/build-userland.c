#include "api.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MANIFEST "/user/userland.units"
#define OBJECTS "/ubuild/obj/"
#define BINARIES "/ubuild/bin/"
#define CACHE "/ubuild/cache/"
#define HASH_START UINT64_C(14695981039346656037)

enum { RULE_LIMIT = 80, HEADER_INPUT_LIMIT = 32, LINK_INPUT_LIMIT = SOLIN_ARG_MAX - 3, EXEC_LIMIT = 512 * 1024 };
enum action { ASSEMBLE, COMPILE, LINK, ALIAS };
static const char *const actions[] = {"as", "cc", "ld", "alias"};

struct receipt {
    uint64_t recipe, artifact;
};

struct rule {
    enum action action;
    const char *name;
    unsigned count;
    const char *files[HEADER_INPUT_LIMIT];
    struct rule *inputs[LINK_INPUT_LIMIT];
    char output[SOLIN_PATH_MAX];
    uint64_t artifact;
};

static char manifest[12288];
static struct rule rules[RULE_LIMIT];
static unsigned count;
static uint64_t tools[ALIAS];
static char *executable;

static bool fail(const char *message, const char *path)
{
    print("build-userland: ");
    print(message);
    print(path);
    print("\n");
    return false;
}

static bool directory(const char *path)
{
    struct solin_file_info info;
    return file_mkdir(path) == 0 ||
        (file_stat(path, &info, SOLIN_FILE_SELF) == 1 && info.kind == SOLIN_FILE_DIRECTORY) ||
        fail("cannot create ", path);
}

static uint64_t hash_bytes(uint64_t hash, const void *bytes, size_t length)
{
    const unsigned char *p = bytes;
    for (size_t i = 0; i < length; ++i)
        hash = (hash ^ p[i]) * UINT64_C(1099511628211);
    return hash;
}

static uint64_t hash_text(uint64_t hash, const char *text)
{
    return hash_bytes(hash, text, strlen(text) + 1);
}

/* The filesystem records whole seconds. Digest the bytes so a same-second
   rewrite triggers a rebuild and a timestamp-only touch does not. */
static bool fingerprint(const char *path, uint64_t *result)
{
    long fd = fd_open(path, SOLIN_FD_RDONLY);
    if (fd < 0)
        return false;
    char buffer[4096];
    uint64_t hash = HASH_START;
    long n;
    while ((n = fd_read(fd, buffer, sizeof(buffer))) > 0)
        hash = hash_bytes(hash, buffer, n);
    fd_close(fd);
    *result = hash;
    return n == 0;
}

static bool run(const char *tool, unsigned argc, const char **argv)
{
    int status;
    const struct solin_spawn_options options = {0, 1, 2, SOLIN_SPAWN_SAME_GROUP, 0};
    long pid = process_spawn(tool, argc, argv, &options);
    return pid > 0 && process_wait(pid, &status, 0) == pid && status == 0;
}

/* Names in each output namespace are simple basenames. */
static bool name_valid(const char *name)
{
    size_t size = strlen(name);
    if (!size || size >= SOLIN_NAME_MAX)
        return false;
    for (const char *p = name; *p; ++p) {
        char c = *p;
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-' && c != '_')
            return false;
    }
    return true;
}

static void path_join(char path[SOLIN_PATH_MAX], const char *prefix, const char *name, const char *suffix)
{
    size_t start = strlen(prefix), length = strlen(name);
    memcpy(path, prefix, start);
    memcpy(path + start, name, length);
    memcpy(path + start + length, suffix, strlen(suffix) + 1);
}

static struct rule *lookup(const char *name, bool object)
{
    for (unsigned i = 0; i < count; ++i)
        if ((rules[i].action < LINK) == object && !strcmp(rules[i].name, name))
            return &rules[i];
    return NULL;
}

static char *word(char **text)
{
    char *p = *text;
    while (*p && *p <= ' ')
        ++p;
    if (!*p || *p == '#')
        return NULL;
    char *start = p;
    while (*p > ' ')
        ++p;
    if (*p)
        *p++ = 0;
    *text = p;
    return start;
}

static bool parse_rule(char *line)
{
    const char *command = word(&line);
    if (!command)
        return true;
    unsigned action = 0;
    while (action <= ALIAS && strcmp(actions[action], command))
        ++action;
    const char *name = word(&line);
    bool object = action < LINK;
    if (action > ALIAS || !name || !name_valid(name) || count == RULE_LIMIT ||
        lookup(name, object) || (object && count && rules[count - 1].action >= LINK) ||
        (object && strlen(name) >= SOLIN_NAME_MAX - 2))
        return false;
    struct rule *rule = &rules[count];
    rule->action = action;
    rule->name = name;
    for (const char *input; (input = word(&line));) {
        unsigned index = rule->count++;
        if (index == (object ? HEADER_INPUT_LIMIT : LINK_INPUT_LIMIT))
            return false;
        if (object) {
            if (input[0] != '/' || strlen(input) >= SOLIN_PATH_MAX)
                return false;
            rule->files[index] = input;
        } else {
            struct rule *dependency = lookup(input, action == LINK);
            if (!dependency)
                return false;
            rule->inputs[index] = dependency;
        }
    }
    if (!rule->count || (action == ALIAS && rule->count != 1))
        return false;
    path_join(rule->output, object ? OBJECTS : BINARIES, name, object ? ".o" : "");
    ++count;
    return true;
}

static bool read_manifest(void)
{
    long n = file_read(MANIFEST, manifest, sizeof(manifest) - 1);
    if (n <= 0)
        return fail("cannot read ", MANIFEST);
    for (char *p = manifest; p < manifest + n; ++p)
        if (!*p)
            return fail("invalid rule in ", MANIFEST);
    for (char *line = manifest; line < manifest + n;) {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        char *next = end + 1;
        *end = 0;
        if (!parse_rule(line))
            return fail("invalid rule in ", MANIFEST);
        line = next;
    }
    return (count && rules[count - 1].action >= LINK) || fail("no targets in ", MANIFEST);
}

static bool recipe_hash(const struct rule *rule, uint64_t *fingerprint_out)
{
    uint64_t hash = hash_text(HASH_START, "solin-userland-v1");
    hash = hash_text(hash, actions[rule->action]);
    if (rule->action < ALIAS)
        hash = hash_bytes(hash, &tools[rule->action], sizeof(tools[0]));
    for (unsigned i = 0; i < rule->count; ++i) {
        uint64_t dependency;
        const char *path;
        if (rule->action < LINK) {
            path = rule->files[i];
            if (!fingerprint(path, &dependency))
                return fail("cannot read input ", path);
        } else {
            path = rule->inputs[i]->output;
            dependency = rule->inputs[i]->artifact;
        }
        hash = hash_text(hash, path);
        hash = hash_bytes(hash, &dependency, sizeof(dependency));
    }
    *fingerprint_out = hash;
    return true;
}

static bool copy_executable(const struct rule *rule)
{
    if (!executable)
        executable = user_alloc(EXEC_LIMIT);
    if (!executable)
        return fail("out of memory copying ", rule->output);
    long n = file_read(rule->inputs[0]->output, executable, EXEC_LIMIT);
    return n > 0 && hash_bytes(HASH_START, executable, n) == rule->inputs[0]->artifact &&
        file_write(rule->output, executable, n, 1) == n;
}

static bool link_inputs_match(const struct rule *rule)
{
    for (unsigned i = 0; i < rule->count; ++i) {
        const struct rule *input = rule->inputs[i];
        uint64_t current;
        if (!fingerprint(input->output, &current) || current != input->artifact)
            return fail("object changed while building ", input->output);
    }
    return true;
}

static bool execute(const struct rule *rule)
{
    print(actions[rule->action]);
    print(" ");
    print(rule->action < LINK ? rule->files[0] : rule->output);
    print("\n");
    switch (rule->action) {
    case ASSEMBLE: {
        const char *argv[] = {"as", "--cpp", rule->files[0], "-o", rule->output};
        return run("/bin/as", sizeof(argv) / sizeof(*argv), argv);
    }
    case COMPILE: {
        const char *argv[] = {"cc", "--user", "-c", rule->files[0], "-o", rule->output};
        return run("/bin/cc", sizeof(argv) / sizeof(*argv), argv);
    }
    case LINK: {
        const char *argv[SOLIN_ARG_MAX] = {"ld", "-u", rule->output};
        for (unsigned i = 0; i < rule->count; ++i)
            argv[3 + i] = rule->inputs[i]->output;
        return run("/bin/ld", 3 + rule->count, argv);
    }
    case ALIAS:
        return copy_executable(rule);
    }
    return false;
}

static bool build(struct rule *rule)
{
    char cache[SOLIN_PATH_MAX];
    path_join(cache, CACHE, rule->name, rule->action < LINK ? ".o" : "");
    struct receipt next;
    if (!recipe_hash(rule, &next.recipe))
        return false;
    struct receipt previous;
    struct solin_file_info info;
    unsigned kind = rule->action < LINK ? SOLIN_FILE_DATA : SOLIN_FILE_EXECUTABLE;
    if (file_read(cache, &previous, sizeof(previous)) == sizeof(previous) &&
        previous.recipe == next.recipe && file_stat(rule->output, &info, SOLIN_FILE_SELF) == 1 &&
        info.kind == kind && fingerprint(rule->output, &rule->artifact) &&
        rule->artifact == previous.artifact)
        return true;

    if (rule->action == LINK && !link_inputs_match(rule))
        return false;
    if (!execute(rule) || !fingerprint(rule->output, &next.artifact))
        return fail("cannot build ", rule->output);
    if (rule->action == LINK && !link_inputs_match(rule))
        return false;
    uint64_t current;
    if (rule->action < LINK && (!recipe_hash(rule, &current) || current != next.recipe))
        return fail("inputs changed while building ", rule->output);
    if (file_write(cache, &next, sizeof(next), 0) != sizeof(next))
        return fail("cannot record ", rule->output);
    rule->artifact = next.artifact;
    return true;
}

static bool read_tools(void)
{
    /* cc dispatches to kcc, and ld dispatches to elfld. */
    const char *const paths[][2] = {
        {"/bin/as", NULL}, {"/bin/cc", "/bin/kcc"}, {"/bin/ld", "/bin/elfld"},
    };
    for (unsigned i = 0; i < ALIAS; ++i) {
        tools[i] = HASH_START;
        for (unsigned j = 0; j < 2 && paths[i][j]; ++j) {
            uint64_t tool;
            if (!fingerprint(paths[i][j], &tool))
                return fail("cannot read ", paths[i][j]);
            tools[i] = hash_bytes(tools[i], &tool, sizeof(tool));
        }
    }
    return true;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        print("Usage: build-userland\n");
        return 1;
    }
    if (!read_manifest() || !directory("/ubuild") || !directory("/ubuild/obj") ||
        !directory("/ubuild/bin") || !directory("/ubuild/cache") || !read_tools())
        return 1;

    for (unsigned i = 0; i < count; ++i)
        if (!build(&rules[i]))
            return 1;
    print("Userland staged at /ubuild/bin.\n");
    return 0;
}
