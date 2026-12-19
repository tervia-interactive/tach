#include <tach.h>
#include <tachc.h>
#include "tachservice.h"

/* svc list | start NAME | stop NAME | status NAME | activate NAME */

static int control_action(const char* command) {
    if (strcmp(command, "list") == 0) return TACH_CONTROL_LIST;
    if (strcmp(command, "start") == 0) return TACH_CONTROL_START;
    if (strcmp(command, "stop") == 0) return TACH_CONTROL_STOP;
    if (strcmp(command, "status") == 0) return TACH_CONTROL_STATUS;
    return 0;
}

int main(int argc, char** argv) {
    const char* command = argc > 1 ? argv[1] : "list";
    const char* name = argc > 2 ? argv[2] : "";
    int action = control_action(command);
    int activate = strcmp(command, "activate") == 0;
    if (!action && !activate) {
        eprintf("usage: svc list|start|stop|status|activate [name]\n");
        return 2;
    }
    int tachd = port_lookup("com.tach.launchd");
    if (tachd < 0) {
        puts_fd(2, "svc: tachd is not running\n");
        return 1;
    }
    int reply = port_create(4);
    if (reply < 0) return 1;

    static ipc_msg_t request;
    static ipc_msg_t answer;
    memset(&request, 0, sizeof(request));
    if (activate) {
        request.header.msg_type = TACH_MSG_ACTIVATE;
        request.header.data_size = sizeof(struct tach_service_activation);
        struct tach_service_activation payload;
        memset(&payload, 0, sizeof(payload));
        payload.reply_port = reply;
        strncpy(payload.name, name, TACH_SERVICE_NAME_MAX - 1);
        memcpy(request.data, &payload, sizeof(payload));
    } else {
        request.header.msg_type = TACH_MSG_CONTROL;
        request.header.data_size = sizeof(struct tach_service_control);
        struct tach_service_control payload;
        memset(&payload, 0, sizeof(payload));
        payload.reply_port = reply;
        payload.action = action;
        strncpy(payload.name, name, TACH_SERVICE_NAME_MAX - 1);
        memcpy(request.data, &payload, sizeof(payload));
    }
    if (port_send(tachd, &request) < 0) {
        puts_fd(2, "svc: send failed\n");
        return 1;
    }
    if (port_recv(reply, &answer, PORT_TIMEOUT_INFINITE) < 0) {
        puts_fd(2, "svc: no reply\n");
        return 1;
    }
    struct tach_service_reply response;
    memcpy(&response, answer.data, sizeof(response));
    if (response.text[0]) {
        size_t length = strlen(response.text);
        (void)write(1, response.text, length);
    } else {
        printf("svc: result %d value %d\n", response.result, response.value);
    }
    port_destroy(reply);
    return response.result < 0;
}
