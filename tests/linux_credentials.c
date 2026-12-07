#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK_DIR "/tmp/credential-check"
#define PRIVATE CHECK_DIR "/private"
#define SHARE CHECK_DIR "/share"
#define STICKY CHECK_DIR "/sticky"
#define SECRET PRIVATE "/key"

enum { DEV = 1000, SHARED = 1001 };

static void put(const char *path, mode_t mode)
{
    int file = open(path, O_WRONLY | O_CREAT | O_EXCL, mode);
    assert(file >= 0);
    assert(write(file, "data", 4) == 4);
    assert(close(file) == 0);
}

static void metadata(const char *path, uid_t uid, gid_t gid, mode_t mode)
{
    struct stat status;
    assert(lstat(path, &status) == 0);
    assert(status.st_uid == uid && status.st_gid == gid && (status.st_mode & 07777) == mode);
}

static void ids(void)
{
    uid_t ruid, euid, suid;
    gid_t rgid, egid, sgid, groups[1];
    assert(getresuid(&ruid, &euid, &suid) == 0 && ruid == DEV && euid == DEV && suid == DEV);
    assert(getresgid(&rgid, &egid, &sgid) == 0 && rgid == DEV && egid == DEV && sgid == DEV);
    assert(getgroups(1, groups) == 1 && groups[0] == SHARED);
}

static void dev(const char *self, const char *native, int private_fd, int readable_fd)
{
    assert(setgroups(1, (gid_t[]){SHARED}) == 0);
    assert(setgid(DEV) == 0 && setuid(DEV) == 0);
    ids();
    assert(setuid(0) == -1 && errno == EPERM);
    assert(setgid(0) == -1 && errno == EPERM);
    assert(setresuid(-1, 0, -1) == -1 && errno == EPERM);
    assert(setgroups(0, NULL) == -1 && errno == EPERM);
    assert(kill(getppid(), 0) == -1 && errno == EPERM);

    assert(open(SECRET, O_RDONLY) == -1 && errno == EACCES);
    assert(open(SHARE "/alias", O_RDONLY) == -1 && errno == EACCES);
    assert(access(PRIVATE "/../share", F_OK) == -1 && errno == EACCES);
    assert(open(PRIVATE, O_RDONLY | O_DIRECTORY) == -1 && errno == EACCES);
    int path_fd = open(PRIVATE, O_PATH | O_DIRECTORY);
    assert(path_fd >= 0);
    char entries[256];
    assert(syscall(SYS_getdents64, path_fd, entries, sizeof(entries)) == -1 && errno == EBADF);
    assert(openat(path_fd, "key", O_RDONLY) == -1 && errno == EACCES);
    assert(close(path_fd) == 0);
    assert(openat(private_fd, "key", O_RDONLY) == -1 && errno == EACCES);
    assert(fchdir(private_fd) == -1 && errno == EACCES);
    assert(chmod(PRIVATE, 0755) == -1 && errno == EPERM);
    assert(chown(PRIVATE, DEV, DEV) == -1 && errno == EPERM);
    assert(open(STICKY "/root", O_RDONLY | O_TRUNC) == -1 && errno == EACCES);
    assert(rename(STICKY "/root", STICKY "/moved") == -1 && errno == EPERM);
    assert(unlink(STICKY "/root") == -1 && errno == EPERM);
    assert(fcntl(readable_fd, F_SETFL, O_RDWR) == 0);
    assert(write(readable_fd, "x", 1) == -1 && errno == EBADF);

    umask(027);
    put(SHARE "/new", 0666);
    assert(mkdir(SHARE "/directory", 0777) == 0);
    assert(symlink("new", SHARE "/link") == 0);
    assert(rename(SHARE "/new", SHARE "/saved") == 0);
    assert(chown(SHARE "/saved", 0, 0) == -1 && errno == EPERM);
    if (native) {
        execl(native, native, (char *)NULL);
        assert(errno == EACCES);
    }
    execl(self, self, "after-exec", (char *)NULL);
    assert(0);
}

static void verify_metadata(void)
{
    metadata(SECRET, 0, 0, 0600);
    metadata(SHARE "/saved", DEV, SHARED, 0640);
    metadata(SHARE "/directory", DEV, SHARED, 02750);
    metadata(SHARE "/link", DEV, SHARED, 0777);
    char content[4];
    int file = open(SHARE "/saved", O_RDONLY);
    assert(file >= 0 && read(file, content, sizeof(content)) == sizeof(content));
    assert(!memcmp(content, "data", sizeof(content)));
    assert(close(file) == 0);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "after-exec")) {
        ids();
        assert(getauxval(AT_UID) == DEV && getauxval(AT_EUID) == DEV);
        assert(getauxval(AT_GID) == DEV && getauxval(AT_EGID) == DEV);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "verify")) {
        verify_metadata();
        puts("Linux ownership persisted.");
        return 0;
    }

    assert(getuid() == 0);
    umask(0);
    assert(mkdir("/tmp", 01777) == 0 || errno == EEXIST);
    assert(mkdir(CHECK_DIR, 0755) == 0);
    assert(mkdir(PRIVATE, 0700) == 0);
    put(SECRET, 0600);
    assert(mkdir(SHARE, 0770) == 0);
    assert(chown(SHARE, 0, SHARED) == 0 && chmod(SHARE, 02770) == 0);
    assert(symlink(SECRET, SHARE "/alias") == 0);
    assert(mkdir(STICKY, 0777) == 0 && chmod(STICKY, 01777) == 0);
    put(STICKY "/root", 0644);
    int private_fd = open(PRIVATE, O_PATH | O_DIRECTORY | O_CLOEXEC);
    int readable_fd = open(STICKY "/root", O_RDONLY | O_CLOEXEC);
    assert(private_fd >= 0 && readable_fd >= 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid)
        dev(argv[0], argc > 1 ? argv[1] : NULL, private_fd, readable_fd);
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    verify_metadata();
    puts("Linux credentials and permissions checks passed.");
}
