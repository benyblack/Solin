#include "api.h"

int main(void)
{
    const char *args[] = {"sh"};
    const struct solin_spawn_options shell = {0, 1, 2, SOLIN_SPAWN_FOREGROUND, 0};
    unsigned fast_exits = 0;
    for (;;) {
        long start = system_uptime();
        long pid = process_spawn("/bin/sh", 1, args, &shell);
        if (pid > 0) {
            long child;
            int status;
            do {
                child = process_wait(0, &status, 0);
            } while (child > 0 && child != pid);
        }
        process_foreground(0);
        if (pid > 0 && system_uptime() != start)
            fast_exits = 0;
        if (pid < 0 || ++fast_exits >= 4) {
            print("init: /bin/sh unavailable or repeatedly exiting. Press Enter to retry.\n");
            char c;
            while (fd_read(0, &c, 1) == 1 && c != '\r' && c != '\n') {}
            fast_exits = 0;
        }
    }
}
