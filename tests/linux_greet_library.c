static _Thread_local char message[] = "Hello from libgreet v" VERSION;

const char *greeting(void)
{
    return message;
}
