#include <stdio.h>

extern const char *greeting(void);

int main(void)
{
    return puts(greeting()) < 0 ? 1 : 7;
}
