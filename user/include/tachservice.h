#ifndef TACH_SERVICE_H
#define TACH_SERVICE_H

/* Wire protocol shared by bootstrapd, tachd and the svc client. Messages
 * travel over kernel ports (ipc_msg_t); fields are copied into msg.data. */
#define TACH_SERVICE_NAME_MAX 64

#define TACH_MSG_REGISTER          1
#define TACH_MSG_LOOKUP            2
#define TACH_MSG_REGISTER_REPLY    3
#define TACH_MSG_LOOKUP_REPLY      4
#define TACH_MSG_ACTIVATE         10
#define TACH_MSG_ACTIVATE_REPLY   11
#define TACH_MSG_CONTROL          20
#define TACH_MSG_CONTROL_REPLY    21

#define TACH_CONTROL_LIST   1
#define TACH_CONTROL_START  2
#define TACH_CONTROL_STOP   3
#define TACH_CONTROL_STATUS 4

struct tach_service_register {
    int reply_port;
    int port;
    char name[TACH_SERVICE_NAME_MAX];
};

struct tach_service_lookup {
    int reply_port;
    char name[TACH_SERVICE_NAME_MAX];
};

struct tach_service_activation {
    int reply_port;
    char name[TACH_SERVICE_NAME_MAX];
};

struct tach_service_control {
    int reply_port;
    int action;
    char name[TACH_SERVICE_NAME_MAX];
};

struct tach_service_reply {
    int result;
    int value;
    char text[512];
};

#endif
