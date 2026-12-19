#include <tach.h>
#include <tachc.h>
#include "tachservice.h"

/* tachd: a small launchd-like supervisor. Services are registered by name on
 * tachd's own port; an ACTIVATE message arriving on that port starts the
 * service on demand (port activation). */

struct service {
    const char* name;
    const char* program;
};

static const struct service g_services[] = {
    {"com.tach.hello", "/bin/echo"},
};
#define SERVICE_COUNT (sizeof(g_services) / sizeof(g_services[0]))

static int send_reply(int reply_port, int result, int value) {
    /* Static, not on the stack: an ipc_msg_t is a full user stack page. */
    static ipc_msg_t reply;
    memset(&reply, 0, sizeof(reply));
    reply.header.msg_type = TACH_MSG_ACTIVATE_REPLY;
    reply.header.data_size = sizeof(struct tach_service_reply);
    struct tach_service_reply payload;
    payload.result = result;
    payload.value = value;
    memcpy(reply.data, &payload, sizeof(payload));
    return port_send(reply_port, &reply);
}

static int start_service(const struct service* service) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        char* arguments[] = {(char*)service->program,
                             (char*)service->name, (char*)0};
        execve(service->program, arguments, (char* const*)0);
        _exit(127);
    }
    return (int)child;
}

int main(void) {
    int port = port_create(32);
    if (port < 0) {
        puts_fd(2, "tachd: cannot create port\n");
        return 1;
    }
    if (port_register("com.tach.launchd", port) < 0) {
        puts_fd(2, "tachd: cannot register launchd port\n");
        return 1;
    }
    for (size_t i = 0; i < SERVICE_COUNT; i++)
        (void)port_register(g_services[i].name, port);
    puts_fd(1, "tachd: ready\n");

    static ipc_msg_t message;
    for (;;) {
        if (port_recv(port, &message, PORT_TIMEOUT_INFINITE) < 0) continue;
        if (message.header.msg_type != TACH_MSG_ACTIVATE) continue;
        struct tach_service_activation request;
        if (message.header.data_size < sizeof(request)) continue;
        memcpy(&request, message.data, sizeof(request));
        request.name[TACH_SERVICE_NAME_MAX - 1] = '\0';

        int result = -1;
        int child = -1;
        for (size_t i = 0; i < SERVICE_COUNT; i++) {
            if (strcmp(request.name, g_services[i].name) != 0) continue;
            child = start_service(&g_services[i]);
            result = child < 0 ? -1 : 0;
            break;
        }
        (void)send_reply(request.reply_port, result, child);
    }
}
