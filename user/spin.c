/* A CPU-bound job that never makes a syscall. */
int main(void)
{
    volatile unsigned long iterations = 0;
    for (;;)
        ++iterations;
}
