#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef GREET
int main(void)
{
    puts("Hello from the extracted tool.");
    return 0;
}
#else
static int metadata(const char *path, mode_t mode, int follow)
{
    struct stat status;
    if (fstatat(AT_FDCWD, path, &status, follow ? 0 : AT_SYMLINK_NOFOLLOW)) {
        perror(path);
        return 0;
    }
    if (status.st_mode == mode && status.st_uid == 1001 && status.st_gid == 1002 &&
        status.st_mtim.tv_sec == 1700000123 &&
        status.st_mtim.tv_nsec == 456789123)
        return 1;
    fprintf(stderr, "%s: mode %o, uid %u, gid %u, mtime %lld.%09ld\n", path, status.st_mode,
            status.st_uid, status.st_gid, (long long)status.st_mtim.tv_sec, status.st_mtim.tv_nsec);
    return 0;
}

static int expected_failure(int status, int error, const char *description)
{
    if (status == -1 && errno == error)
        return 1;
    fprintf(stderr, "%s: result %d, errno %d\n", description, status, errno);
    return 0;
}

static int mutations(void)
{
    struct stat status;
    char *args[] = {"tools/nested/greet-data", NULL};
    char *env[] = {NULL};
    int file = open("linux-file", O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (file < 0 || fstat(file, &status) || (status.st_mode & 0777) != 0644 ||
        write(file, "data", 4) != 4 || close(file) ||
        chmod("existing", 0640) ||
        symlink("linux-file", "linux-link") ||
        rename("linux-link", "moved-link") ||
        lstat("moved-link", &status) || !S_ISLNK(status.st_mode) ||
        stat("moved-link", &status) || status.st_size != 4 ||
        unlink("moved-link") || stat("linux-file", &status) || status.st_size != 4 ||
        symlink("/bin/fixture", "protected-files") ||
        !expected_failure(open("protected-files", O_WRONLY | O_TRUNC), EBUSY, "protected open") ||
        !expected_failure(chmod("protected-files", 0600), EBUSY, "protected chmod") ||
        symlink("/var/lib/pkg", "protected-db") ||
        !expected_failure(rename("linux-file", "protected-db/fixture"), EBUSY, "protected rename") ||
        !expected_failure(unlinkat(AT_FDCWD, "protected-db/fixture", AT_REMOVEDIR), EBUSY,
                          "protected unlink") ||
        mkdir("ordinary-dir", 0755) || symlink("ordinary-dir", "empty-link") ||
        symlink("/proc", "mounted-proc") ||
        !expected_failure(open("mounted-proc/uncreated", O_WRONLY | O_CREAT, 0600), EROFS,
                          "read-only proc alias")) {
        fprintf(stderr, "Mutation checks stopped with errno %d.\n", errno);
        return 1;
    }
    if (access("linux-file", X_OK) == 0 || errno != EACCES)
        return 1;
    if (!expected_failure(execve(args[0], args, env), EACCES, "non-executable ELF"))
        return 1;
    args[0] = "native/hello";
    if (!expected_failure(execve(args[0], args, env), ENOEXEC, "native ELF in Linux execve"))
        return 1;
    puts("File and protected path checks passed.");
    return 0;
}

static int boot_protection(void)
{
    if (symlink("/boot/.release-live", "boot-file") ||
        symlink("/boot", "boot-alias") ||
        !expected_failure(open("boot-file", O_WRONLY | O_TRUNC), EBUSY, "managed boot open") ||
        !expected_failure(chmod("boot-file", 0600), EBUSY, "managed boot chmod") ||
        !expected_failure(unlink("boot-alias/.release-live"), EBUSY, "managed boot unlink") ||
        !expected_failure(rename("existing", "boot-alias/.release-live"), EBUSY,
                          "managed boot rename"))
        return 1;
    puts("Managed boot path checks passed.");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "mutations"))
        return mutations();
    if (argc == 2 && !strcmp(argv[1], "boot-protection"))
        return boot_protection();
    char link[32] = {0};
    int directory = open("tools", O_RDONLY | O_DIRECTORY);
    if (!metadata("tools", S_IFDIR | 0750, 0) ||
        !metadata("tools/nested", S_IFDIR | 0710, 0) ||
        !metadata("tools/nested/greet", S_IFREG | 0751, 0) ||
        !metadata("tools/nested/note", S_IFREG | 0640, 0) ||
        !metadata("tools/greet", S_IFLNK | 0777, 0) ||
        !metadata("tools/greet", S_IFREG | 0751, 1) ||
        !metadata("tools/alias/greet", S_IFREG | 0751, 1) ||
        directory < 0 ||
        readlinkat(directory, "greet", link, sizeof(link)) != sizeof("nested/greet") - 1 ||
        strcmp(link, "nested/greet") ||
        readlinkat(directory, "greet", link, 3) != 3 ||
        openat(directory, "greet", O_RDONLY | O_NOFOLLOW) != -1 || errno != ELOOP ||
        openat(directory, "loop-a", O_RDONLY) != -1 || errno != ELOOP ||
        openat(directory, "dangling", O_RDONLY) != -1 || errno != ENOENT ||
        unlinkat(directory, "alias/", AT_REMOVEDIR) != -1 || errno != ENOTDIR ||
        close(directory))
        return 1;
    puts("Archive metadata matches.");
    return 0;
}
#endif
