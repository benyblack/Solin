#ifndef SOLIN_PROCESS_ABI_H
#define SOLIN_PROCESS_ABI_H

#define SOLIN_PAGE_SIZE 4096

#define SOLIN_USER_TEXT  0x40200000
#define SOLIN_TEXT_SIZE  0x00040000
#define SOLIN_USER_DATA  0x40240000
#define SOLIN_DATA_SIZE  0x00040000
#define SOLIN_USER_HEAP  0x40280000
#define SOLIN_HEAP_SIZE  0x00100000
#define SOLIN_USER_STACK 0x403f0000
#define SOLIN_STACK_SIZE 0x00010000

#define SOLIN_SYS_ALLOC 9
#define SOLIN_SYS_PROCESS_ALARM 73
#define SOLIN_SYS_SERVICE_LISTENS 74
#define SOLIN_PROCESS_TIMED_OUT 124

#define SOLIN_SYS_SPAWN 16
#define SOLIN_SYS_WAIT 17
#define SOLIN_SYS_KILL 18
#define SOLIN_SYS_FOREGROUND 19
#define SOLIN_SYS_CHDIR 20
#define SOLIN_SYS_GETCWD 21
#define SOLIN_SYS_MKDIR 22
#define SOLIN_SYS_REMOVE 23
#define SOLIN_SYS_TOUCH 24
#define SOLIN_SYS_UPTIME 25
#define SOLIN_SYS_MEMORY 26
#define SOLIN_SYS_POWEROFF 27
#define SOLIN_SYS_REBOOT 28
#define SOLIN_SYS_PROCESS_INFO 29

#define SOLIN_SPAWN_FOREGROUND 1
#define SOLIN_SPAWN_SAME_GROUP 2
#define SOLIN_SPAWN_SUPERVISED 4
#define SOLIN_WAIT_NOHANG 1
#define SOLIN_PROCESS_INTERRUPTED 130
#define SOLIN_PROCESS_NAME_MAX 32
#define SOLIN_PROCESS_MAX 11

#ifndef __ASSEMBLER__
struct solin_spawn_options {
    int input_fd, output_fd, error_fd;
    unsigned flags;
    unsigned long group;
};

enum solin_process_error {
    SOLIN_PROCESS_FULL = -20,
    SOLIN_PROCESS_ARGUMENTS = -21,
    SOLIN_PROCESS_GROUP = -22,
    SOLIN_PROCESS_DESCRIPTORS = -23,
    SOLIN_PROCESS_NOT_EXECUTABLE = -24,
    SOLIN_PROCESS_EXEC_DENIED = -25,
    SOLIN_PROCESS_INTERPRETER_LOOP = -26,
};

enum solin_process_state {
    SOLIN_PROCESS_RUNNING,
    SOLIN_PROCESS_RUNNABLE,
    SOLIN_PROCESS_WAITING,
    SOLIN_PROCESS_EXITED,
};

struct solin_process_info {
    unsigned long pid;
    unsigned state;
    char name[SOLIN_PROCESS_NAME_MAX];
};

struct solin_memory_info {
    unsigned long total_kib, reserved_kib, free_kib;
};
#endif

#endif
