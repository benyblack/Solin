#ifndef SOLIN_SERVICE_ABI_H
#define SOLIN_SERVICE_ABI_H

#define SOLIN_SYS_SERVICE_CALL 60
#define SOLIN_SYS_SERVICE_CONTROL 61
#define SOLIN_SYS_UPTIME_MS 62

#ifndef __ASSEMBLER__
enum solin_service_operation {
    SVC_START,
    SVC_STOP,
    SVC_RESTART,
    SVC_STATUS,
    SVC_LOG,
    SVC_LIST,
    SVC_QUIESCE,
    SVC_RELEASE,
    SVC_RESTORE_QUIESCE,
    SVC_BACKUP_QUIESCE,
};

enum solin_service_control {
    SOLIN_SERVICE_REGISTER,
    SOLIN_SERVICE_READY,
    SOLIN_SERVICE_WAIT_READY,
    SOLIN_SERVICE_RECEIVE,
    SOLIN_SERVICE_REPLY,
    SOLIN_SERVICE_STOP_TREE,
    SOLIN_SERVICE_LOG_OPEN,
    SOLIN_SERVICE_LOG_READ,
    SOLIN_SERVICE_LOG_CLEAR,
    SOLIN_SERVICE_OWNER_ALIVE,
    SOLIN_SERVICE_SET_LEASE,
    SOLIN_SERVICE_FREEZE_DATA,
    SOLIN_SERVICE_LEASE_CONFIRMED,
};

enum solin_service_error {
    SOLIN_SERVICE_OFFLINE = -60,
    SOLIN_SERVICE_TIMEOUT = -61,
};

#define SOLIN_SERVICE_MAX 16
#define SOLIN_SERVICE_LOG_MAX 4096
#define SOLIN_SERVICE_NAME_SIZE 32
#define SOLIN_SERVICE_PATH_SIZE 192
#define SOLIN_SERVICE_REPLY_SIZE 4608

struct solin_service_request {
    unsigned operation;
    char name[SOLIN_SERVICE_NAME_SIZE];
};

struct solin_service_result {
    int status;
    unsigned active;
    unsigned long pid;
    char path[SOLIN_SERVICE_PATH_SIZE];
    unsigned length;
    char text[SOLIN_SERVICE_REPLY_SIZE];
};
#endif

#endif
