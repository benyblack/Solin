#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

/* UTM ships QEMU as a library. Run its ordinary system-emulator entry points. */
int main(int argc, char **argv)
{
    const char *path = getenv("SOLIN_QEMU_LIBRARY");
    if (!path) {
        fputs("Missing SOLIN_QEMU_LIBRARY.\n", stderr);
        return 1;
    }
    void *lib = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    void (*init)(int, char **) = dlsym(lib, "qemu_init");
    int (*loop)(void) = dlsym(lib, "qemu_main_loop");
    void (*cleanup)(int) = dlsym(lib, "qemu_cleanup");
    if (!init || !loop || !cleanup) {
        fputs("UTM does not expose the expected QEMU entry points.\n", stderr);
        return 1;
    }
    init(argc, argv);
    int status = loop();
    cleanup(status);
    return status;
}
