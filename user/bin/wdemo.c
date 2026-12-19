#include <tach.h>
#include <tachc.h>
#include "tachwindow.h"

/* wdemo: creates a solid surface and asks the compositor to show it. */
int main(void) {
    int window_port = port_lookup(TACH_WINDOW_SERVICE);
    if (window_port < 0) {
        puts_fd(2, "wdemo: compositor is not running\n");
        return 1;
    }
    int surface = open("/tmp/window.surface", O_WRONLY | O_CREAT | O_TRUNC);
    if (surface < 0) {
        puts_fd(2, "wdemo: cannot create surface\n");
        return 1;
    }
    unsigned color = 0x0000FF00u; /* green in 0x00RRGGBB */
    for (int i = 0; i < 64 * 64; i++) (void)write(surface, &color, 4);
    (void)close(surface);

    int reply = port_create(4);
    if (reply < 0) return 1;
    static ipc_msg_t request;
    memset(&request, 0, sizeof(request));
    request.header.msg_type = TACH_WINDOW_MSG_REQUEST;
    request.header.data_size = sizeof(struct tach_window_request);
    struct tach_window_request payload;
    payload.reply_port = reply;
    payload.x = 16;
    payload.y = 16;
    payload.width = 64;
    payload.height = 64;
    strncpy(payload.surface, "/tmp/window.surface",
            sizeof(payload.surface) - 1);
    payload.surface[sizeof(payload.surface) - 1] = '\0';
    memcpy(request.data, &payload, sizeof(payload));
    if (port_send(window_port, &request) < 0) {
        puts_fd(2, "wdemo: cannot contact compositor\n");
        return 1;
    }
    static ipc_msg_t answer;
    if (port_recv(reply, &answer, PORT_TIMEOUT_INFINITE) < 0) return 1;
    struct tach_window_reply response;
    memcpy(&response, answer.data, sizeof(response));
    printf("wdemo: window %d (result %d)\n", response.window_id,
           response.result);
    return response.result < 0;
}
