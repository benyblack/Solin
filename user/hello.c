#include <stddef.h>

long console_write(const char *text, size_t length);

int main(void)
{
    const char message[] = "Hello from user mode!\n";
    return console_write(message, sizeof(message) - 1) == sizeof(message) - 1 ? 0 : 1;
}
