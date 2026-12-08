/* Forward real SFTP packets until a save requests its final rename. Exiting
   here drops the subsystem channel after the staged bytes have been written. */
#include <stdbool.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum { PACKET_LIMIT = 256 * 1024 };

static bool transfer(int fd, void *memory, unsigned size, bool writing)
{
    char *bytes = memory;
    while (size) {
        ssize_t count = writing ? write(fd, bytes, size) : read(fd, bytes, size);
        if (count <= 0)
            return false;
        bytes += count;
        size -= (unsigned)count;
    }
    return true;
}

static unsigned frame_size(const unsigned char *p)
{
    return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

static bool relay(int input, int output, unsigned char *packet, bool request)
{
    if (!transfer(input, packet, 4, false))
        return false;
    unsigned size = frame_size(packet);
    if (!size || size > PACKET_LIMIT)
        return false;
    unsigned char *body = packet + 4;
    if (!transfer(input, body, size, false))
        return false;
    const char rename[] = "posix-rename@openssh.com";
    if (request && size >= 9 + sizeof(rename) - 1 && body[0] == 200 &&
        frame_size(body + 5) == sizeof(rename) - 1 &&
        !memcmp(body + 9, rename, sizeof(rename) - 1))
        return false;
    return transfer(output, packet, size + 4, true);
}

int main(void)
{
    static unsigned char packet[PACKET_LIMIT + 4];
    int input[2], output[2];
    if (pipe(input) < 0 || pipe(output) < 0)
        return 1;
    pid_t pid = vfork();
    if (pid < 0)
        return 1;
    if (!pid) {
        const char path[] = "/usr/lib/ssh/sftp-stock";
        if (dup2(input[0], STDIN_FILENO) < 0 || dup2(output[1], STDOUT_FILENO) < 0)
            _exit(1);
        close(input[0]);
        close(input[1]);
        close(output[0]);
        close(output[1]);
        execl(path, path, (char *)NULL);
        _exit(1);
    }
    close(input[0]);
    close(output[1]);
    while (relay(STDIN_FILENO, input[1], packet, true) &&
           relay(output[0], STDOUT_FILENO, packet, false)) {
        /* One reply for each request from the Files client. */
    }
    close(input[1]);
    close(output[0]);
    waitpid(pid, NULL, 0);
    return 1;
}
