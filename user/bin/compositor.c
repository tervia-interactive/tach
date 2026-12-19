#include <tach.h>
#include <tachc.h>
#include "tachwindow.h"

/* compositor: window server over ports. Clients send a surface (a tmpfs
 * file with 32-bpp pixels) and the compositor blits it into /dev/fb0. */

static int g_fb = -1;
static unsigned g_pitch;
static unsigned g_height;
static int g_next_window = 1;
static char g_row[4096];

static unsigned parse_field(const char* text, const char* name) {
    size_t length = strlen(name);
    for (const char* cursor = text; *cursor; cursor++) {
        if (strncmp(cursor, name, length) != 0) continue;
        return (unsigned)atoi(cursor + length);
    }
    return 0;
}

static int read_fb_info(void) {
    int fd = open("/proc/fb0", O_RDONLY);
    if (fd < 0) return -1;
    char text[256];
    ssize_t count = read(fd, text, sizeof(text) - 1);
    (void)close(fd);
    if (count <= 0) return -1;
    text[count] = '\0';
    g_pitch = parse_field(text, "pitch ");
    g_height = parse_field(text, "height ");
    unsigned bpp = parse_field(text, "bpp ");
    return (g_pitch && g_height && bpp == 32) ? 0 : -1;
}

static int blit(const struct tach_window_request* request) {
    if (request->x < 0 || request->y < 0 || request->width <= 0 ||
        request->height <= 0)
        return -1;
    int surface = open(request->surface, O_RDONLY);
    if (surface < 0) return -1;
    unsigned width = (unsigned)request->width;
    if (width * 4u > sizeof(g_row)) width = sizeof(g_row) / 4u;
    int result = 0;
    for (int row = 0; row < request->height; row++) {
        ssize_t count = read(surface, g_row, width * 4u);
        if (count <= 0) break;
        off_t offset = (off_t)(request->y + row) * (off_t)g_pitch +
                       (off_t)request->x * 4;
        if (lseek(g_fb, offset, SEEK_SET) < 0 ||
            write(g_fb, g_row, (size_t)count) != count) {
            result = -1;
            break;
        }
    }
    (void)close(surface);
    return result;
}

int main(void) {
    if (read_fb_info() < 0 || (g_fb = open("/dev/fb0", O_RDWR)) < 0) {
        puts_fd(2, "compositor: no framebuffer\n");
        return 1;
    }
    int port = port_create(16);
    if (port < 0 || port_register(TACH_WINDOW_SERVICE, port) < 0) {
        puts_fd(2, "compositor: cannot create service port\n");
        return 1;
    }
    puts_fd(1, "compositor: ready\n");
    static ipc_msg_t message;
    for (;;) {
        if (port_recv(port, &message, PORT_TIMEOUT_INFINITE) < 0) continue;
        if (message.header.data_size < sizeof(struct tach_window_request))
            continue;
        struct tach_window_request request;
        memcpy(&request, message.data, sizeof(request));
        request.surface[sizeof(request.surface) - 1] = '\0';
        int result = blit(&request);
        static ipc_msg_t reply;
        memset(&reply, 0, sizeof(reply));
        reply.header.msg_type = TACH_WINDOW_MSG_REPLY;
        reply.header.data_size = sizeof(struct tach_window_reply);
        struct tach_window_reply payload;
        payload.result = result;
        payload.window_id = result == 0 ? g_next_window++ : -1;
        memcpy(reply.data, &payload, sizeof(payload));
        (void)port_send(request.reply_port, &reply);
    }
}
