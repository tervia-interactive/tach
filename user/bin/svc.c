#include <tach.h>
#include <tachc.h>
#include "tachservice.h"

/* svc <name>: asks bootstrapd where a service lives, then asks tachd to
 * activate it. Exercises the whole bootstrap -> launchd -> service chain. */

int main(int argc, char** argv) {
    const char* name = argc > 1 ? argv[1] : "com.tach.hello";
    int bootstrap = port_lookup("com.tach.bootstrap");
    if (bootstrap < 0) {
        puts_fd(2, "svc: bootstrapd is not running\n");
        return 1;
    }
    int reply = port_create(4);
    if (reply < 0) {
        puts_fd(2, "svc: cannot create reply port\n");
        return 1;
    }

    /* Static, not on the stack: an ipc_msg_t is a full user stack page. */
    static ipc_msg_t request;
    static ipc_msg_t answer;
    memset(&request, 0, sizeof(request));
    request.header.msg_type = TACH_MSG_LOOKUP;
    request.header.data_size = sizeof(struct tach_service_lookup);
    struct tach_service_lookup lookup;
    lookup.reply_port = reply;
    strncpy(lookup.name, name, TACH_SERVICE_NAME_MAX - 1);
    lookup.name[TACH_SERVICE_NAME_MAX - 1] = '\0';
    memcpy(request.data, &lookup, sizeof(lookup));
    if (port_send(bootstrap, &request) < 0) {
        puts_fd(2, "svc: lookup send failed\n");
        return 1;
    }

    if (port_recv(reply, &answer, PORT_TIMEOUT_INFINITE) < 0 ||
        answer.header.msg_type != TACH_MSG_LOOKUP_REPLY) {
        puts_fd(2, "svc: no lookup reply\n");
        return 1;
    }
    struct tach_service_reply lookup_reply;
    memcpy(&lookup_reply, answer.data, sizeof(lookup_reply));
    if (lookup_reply.result < 0) {
        eprintf("svc: service %s not found\n", name);
        return 1;
    }

    memset(&request, 0, sizeof(request));
    request.header.msg_type = TACH_MSG_ACTIVATE;
    request.header.data_size = sizeof(struct tach_service_activation);
    struct tach_service_activation activation;
    activation.reply_port = reply;
    strncpy(activation.name, name, TACH_SERVICE_NAME_MAX - 1);
    activation.name[TACH_SERVICE_NAME_MAX - 1] = '\0';
    memcpy(request.data, &activation, sizeof(activation));
    if (port_send(lookup_reply.value, &request) < 0) {
        puts_fd(2, "svc: activation send failed\n");
        return 1;
    }

    if (port_recv(reply, &answer, PORT_TIMEOUT_INFINITE) < 0 ||
        answer.header.msg_type != TACH_MSG_ACTIVATE_REPLY) {
        puts_fd(2, "svc: no activation reply\n");
        return 1;
    }
    struct tach_service_reply activation_reply;
    memcpy(&activation_reply, answer.data, sizeof(activation_reply));
    printf("svc: %s activated (pid %d)\n", name, activation_reply.value);
    port_destroy(reply);
    return activation_reply.result < 0;
}
