#ifndef TACH_WINDOW_H
#define TACH_WINDOW_H

/* Window-server protocol over kernel ports (bootstrap name below). A client
 * writes a 32-bpp surface to a tmpfs file and asks the compositor to blit it
 * at (x, y). */
#define TACH_WINDOW_SERVICE "com.tach.window"
#define TACH_WINDOW_MSG_REQUEST 1
#define TACH_WINDOW_MSG_REPLY   2

struct tach_window_request {
    int reply_port;
    int x;
    int y;
    int width;
    int height;
    char surface[64];
};

struct tach_window_reply {
    int result;
    int window_id;
};

#endif
