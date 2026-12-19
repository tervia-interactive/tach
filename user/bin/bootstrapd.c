#include <tach.h>
#include <tachc.h>
#include "tachservice.h"

/* bootstrapd: the name server for tach services. It owns the well-known
 * "com.tach.bootstrap" port and answers REGISTER/LOOKUP requests. */

#define BOOTSTRAP_PORT "com.tach.bootstrap"

static int send_reply(int reply_port, int type, int result, int value) {
    /* Static, not on the stack: the user stack grows one page at a time and
     * an ipc_msg_t alone is a full 4 KiB page. */
    static ipc_msg_t reply;
    memset(&reply, 0, sizeof(reply));
    reply.header.msg_type = (unsigned int)type;
    reply.header.data_size = sizeof(struct tach_service_reply);
    struct tach_service_reply payload;
    payload.result = result;
    payload.value = value;
    memcpy(reply.data, &payload, sizeof(payload));
    return port_send(reply_port, &reply);
}

int main(void) {
    int port = port_create(32);
    if (port < 0) {
        puts_fd(2, "bootstrapd: cannot create port\n");
        return 1;
    }
    if (port_register(BOOTSTRAP_PORT, port) < 0) {
        puts_fd(2, "bootstrapd: cannot register name\n");
        return 1;
    }
    puts_fd(1, "bootstrapd: ready\n");
    static ipc_msg_t message;
    for (;;) {
        if (port_recv(port, &message, PORT_TIMEOUT_INFINITE) < 0) continue;
        if (message.header.msg_type == TACH_MSG_REGISTER) {
            struct tach_service_register request;
            if (message.header.data_size < sizeof(request)) continue;
            memcpy(&request, message.data, sizeof(request));
            request.name[TACH_SERVICE_NAME_MAX - 1] = '\0';
            int result = port_register(request.name, request.port);
            (void)send_reply(request.reply_port, TACH_MSG_REGISTER_REPLY,
                             result, request.port);
        } else if (message.header.msg_type == TACH_MSG_LOOKUP) {
            struct tach_service_lookup request;
            if (message.header.data_size < sizeof(request)) continue;
            memcpy(&request, message.data, sizeof(request));
            request.name[TACH_SERVICE_NAME_MAX - 1] = '\0';
            int found = port_lookup(request.name);
            (void)send_reply(request.reply_port, TACH_MSG_LOOKUP_REPLY,
                             found < 0 ? -1 : 0, found);
        }
    }
}
