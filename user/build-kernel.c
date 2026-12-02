/* Compile the same manifest the bootstrap Docker build uses. Stop at the first
   failed tool and publish the final ELF only after every input has rebuilt. */
#include "api.h"
#include <stdbool.h>
#include <string.h>

#define STR1(x) #x
#define STR(x) STR1(x)
static bool run(const char *tool, const char **argv, unsigned argc)
{
    int status;
    long pid = process_spawn(tool, argc, argv, 0);
    if (pid > 0 && process_wait(pid, &status, 0) == pid && !status) return true;
    print("build-kernel: failed running ");
    print(tool);
    print("\n");
    return false;
}

int main(int argc, char **argv)
{
    char manifest[4096], list[4096];
    size_t used = 0;
    if (argc > 2) { print("Usage: build-kernel [OUTPUT.elf]\n"); return 1; }
    const char *output = argc == 2 ? argv[1] : "/kbuild/solin.elf";
    long n = file_read("/kernel/units", manifest, sizeof(manifest)-1);
    if (n <= 0) { print("build-kernel: cannot read /kernel/units\n"); return 1; }
    manifest[n] = 0;
    struct solin_file_info info;
    if (file_mkdir("/kbuild") < 0 && (file_stat("/kbuild", &info, SOLIN_FILE_SELF) != 1 ||
        info.kind != SOLIN_FILE_DIRECTORY)) { print("build-kernel: cannot create /kbuild\n"); return 1; }
    for (char *p = manifest; *p;) {
        while (*p && *p <= ' ') ++p;
        if (!*p) break;
        char *unit = p;
        while (*p > ' ') ++p;
        if (*p) *p++ = 0;
        size_t len = strlen(unit);
        if (len < 3 || len >= SOLIN_PATH_MAX-1 || unit[len-2] != '.' ||
            (unit[len-1] != 'c' && unit[len-1] != 'S')) {
            print("build-kernel: invalid source path in manifest\n"); return 1;
        }
        char source[SOLIN_PATH_MAX] = "/", obj[SOLIN_PATH_MAX] = "/kbuild/";
        memcpy(source+1, unit, len+1);
        const char *name = unit;
        for (char *s = unit; *s; ++s) if (*s == '/') name = s+1;
        size_t name_len = strlen(name);
        if (name_len < 3 || name_len >= SOLIN_NAME_MAX) return 1;
        memcpy(obj+8, name, name_len+1);
        obj[8+name_len-1] = 'o';
        bool assembly = unit[len-1] == 'S';
        print(assembly ? "as " : "cc "); print(source); print("\n");
        const char *as[] = {"as", source, "-o", obj};
        const char *cc[] = {"cc", "--kernel", "-I", "/kernel", "-I", "/boot",
                            "-DSOLIN_RAM_MIB=" STR(SOLIN_RAM_MIB), "-c", source, "-o", obj};
        if (!(assembly ? run("/bin/as", as, sizeof(as)/sizeof(*as)) :
                         run("/bin/cc", cc, sizeof(cc)/sizeof(*cc)))) return 1;
        size_t length = strlen(obj);
        if (length + 1 > sizeof(list)-used) return 1;
        memcpy(list+used, obj, length);
        used += length;
        list[used++] = '\n';
    }
    if (!used || file_write("/kbuild/objects", list, used, 0) != (long)used) {
        print("build-kernel: cannot write object list\n"); return 1;
    }
    const char *ld[] = {"ld", "-k", output, "@/kbuild/objects"};
    print("ld "); print(output); print("\n");
    return run("/bin/ld", ld, 4) ? 0 : 1;
}
