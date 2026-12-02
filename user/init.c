#include "api.h"
#include "service_runtime.h"

int main(void)
{
    const char *network_args[] = {"netup"};
    long network = process_spawn("/bin/netup", 1, network_args, 0);
    if (network > 0)
        process_wait(network, 0, 0);

    const char *service_args[] = {"svcd"};
    const struct solin_spawn_options service = {-1, 1, 2, 0, 0};
    long supervisor = process_spawn("/bin/svcd", 1, service_args, &service);
    if (supervisor <= 0 || service_wait_ready(supervisor) < 0)
        print("init: Service supervisor unavailable.\n");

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
