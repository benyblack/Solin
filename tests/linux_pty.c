#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t alarm_received;

static void handle_alarm(int signal)
{
    alarm_received = signal;
}

static void check_xterm_startup(void)
{
    assert(seteuid(geteuid()) == 0 && setegid(getegid()) == 0);
    assert(alarm(2) == 0);
    assert(open("/dev/tty", O_RDWR) < 0 && errno == ENXIO);
    alarm(0);
    assert(errno == ENXIO);

    assert(signal(SIGALRM, handle_alarm) != SIG_ERR);
    const struct itimerval timer = {.it_value = {0, 100000}};
    assert(setitimer(ITIMER_REAL, &timer, NULL) == 0);
    assert(nanosleep(&(struct timespec){1, 0}, NULL) < 0 && errno == EINTR);
    assert(alarm_received == SIGALRM);
    struct itimerval disarmed;
    assert(getitimer(ITIMER_REAL, &disarmed) == 0);
    assert(!disarmed.it_value.tv_sec && !disarmed.it_value.tv_usec);
}

static void expect_output(int master, const char *marker)
{
    char output[256] = "";
    size_t used = 0;
    struct pollfd read_end = {master, POLLIN, 0};
    while (!strstr(output, marker)) {
        assert(poll(&read_end, 1, 2000) == 1 && (read_end.revents & POLLIN));
        ssize_t size = read(master, output + used, sizeof(output) - used - 1);
        assert(size > 0);
        used += size;
        output[used] = 0;
    }
}

static void run_session(int master, const char *path)
{
    gid_t groups[2];
    assert(getgroups(2, groups) == 2 && groups[0] == 0 && groups[1] == 5);
    assert(close(master) == 0);
    assert(setsid() == getpid());
    int slave = open(path, O_RDWR);
    assert(slave >= 0);
    int tty = open("/dev/tty", O_RDWR);
    assert(tty >= 0 && tcgetsid(tty) == getpid() && tcgetpgrp(tty) == getpgrp());
    char fd_path[40], target[32];
    snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%d", slave);
    ssize_t length = readlink(fd_path, target, sizeof(target));
    assert(length == (ssize_t)strlen(path) && !memcmp(path, target, length));
    struct winsize size;
    assert(ioctl(slave, TIOCGWINSZ, &size) == 0 && size.ws_row == 25 && size.ws_col == 81);
    assert(write(slave, "ready\n", 6) == 6);
    char input[16];
    assert(read(slave, input, sizeof(input)) == 5 && !memcmp(input, "ping\n", 5));

    assert(signal(SIGTTOU, SIG_IGN) != SIG_ERR);
    pid_t job = fork();
    assert(job >= 0);
    if (!job) {
        assert(setpgid(0, 0) == 0);
        assert(read(slave, input, sizeof(input)) == 5 && !memcmp(input, "done\n", 5));
        _exit(7);
    }
    int status;
    assert(waitpid(job, &status, WUNTRACED) == job);
    assert(WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTIN);
    assert(tcsetpgrp(tty, job) == 0 && kill(-job, SIGCONT) == 0);
    assert(waitpid(job, &status, WCONTINUED) == job && WIFCONTINUED(status));
    assert(write(slave, "job ready\n", 10) == 10);
    assert(waitpid(job, &status, WUNTRACED) == job);
    assert(WIFSTOPPED(status) && WSTOPSIG(status) == SIGTSTP);
    assert(tcsetpgrp(tty, getpgrp()) == 0 && tcgetpgrp(tty) == getpgrp());
    assert(tcsetpgrp(tty, job) == 0 && kill(-job, SIGCONT) == 0);
    assert(write(slave, "job resumed\n", 12) == 12);
    assert(waitpid(job, &status, 0) == job && WIFEXITED(status) && WEXITSTATUS(status) == 7);
    assert(tcsetpgrp(tty, getpgrp()) == 0);
    assert(write(slave, "job complete\n", 13) == 13);
    assert(read(slave, input, sizeof(input)) == 0);
    _exit(8); /* The foreground session receives SIGHUP when its master closes. */
}

int main(void)
{
    check_xterm_startup();
    assert(setgroups(0, NULL) == 0 && getgroups(0, NULL) == 0);
    assert(setgroups(2, (gid_t[]){0, 5}) == 0);
    assert(getgroups(0, NULL) == 2);
    assert(getgroups(1, (gid_t[1]){0}) < 0 && errno == EINVAL);
    int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    assert(master >= 0);
    int number;
    assert(ioctl(master, TIOCGPTN, &number) == 0);
    char path[32];
    assert(ptsname_r(master, path, sizeof(path)) == 0);
    assert(open(path, O_RDWR | O_NOCTTY) < 0 && errno == EIO);
    assert(grantpt(master) == 0 && unlockpt(master) == 0);
    struct stat status;
    assert(stat(path, &status) == 0 && S_ISCHR(status.st_mode));
    int probe = open(path, O_RDWR | O_NOCTTY);
    assert(probe >= 0 && close(probe) == 0);
    struct winsize size = {25, 81, 0, 0};
    assert(ioctl(master, TIOCSWINSZ, &size) == 0);

    pid_t shell = fork();
    assert(shell >= 0);
    if (!shell)
        run_session(master, path);
    assert(setgroups(0, NULL) == 0 && getgroups(0, NULL) == 0);
    /* A slave may briefly be absent while the child opens it. */
    probe = open(path, O_RDWR | O_NOCTTY);
    assert(probe >= 0);
    expect_output(master, "ready\r\n");
    assert(close(probe) == 0 && write(master, "ping\r", 5) == 5);
    expect_output(master, "job ready\r\n");
    assert(write(master, "\032", 1) == 1);
    expect_output(master, "job resumed\r\n");
    assert(write(master, "done\r", 5) == 5);
    expect_output(master, "job complete\r\n");
    assert(close(master) == 0);
    int child_status;
    assert(waitpid(shell, &child_status, 0) == shell);
    assert(WIFSIGNALED(child_status) && WTERMSIG(child_status) == SIGHUP);
    assert(stat(path, &status) < 0 && errno == ENOENT);
    int reused;
    master = posix_openpt(O_RDWR | O_NOCTTY);
    assert(master >= 0 && ioctl(master, TIOCGPTN, &reused) == 0 && reused == number);
    assert(close(master) == 0);
    puts("Linux PTY and job control checks passed.");
}
