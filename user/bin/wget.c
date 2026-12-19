#include <tach.h>
#include <tachc.h>
#include "netutil.h"

/* wget <host|ip> [port] [path]: HTTP/1.0 GET, prints the response. */
int main(int argc, char** argv) {
    const char* host = argc > 1 ? argv[1] : "10.0.2.2";
    int port = argc > 2 ? atoi(argv[2]) : 80;
    const char* path = argc > 3 ? argv[3] : "/";
    unsigned int address = netutil_parse_ip(host);
    if (!address && netutil_resolve(host, &address) < 0) {
        eprintf("wget: cannot resolve %s\n", host);
        return 1;
    }
    int fd = socket(SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        eprintf("wget: socket failed (%d)\n", fd);
        return 1;
    }
    struct net_sockaddr target;
    target.family = AF_INET;
    target.port = (unsigned short)port;
    target.address = address;
    if (connect(fd, &target) < 0) {
        eprintf("wget: connect failed\n");
        return 1;
    }
    char request[256];
    int length = snprintf(request, sizeof(request),
                          "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n", path, host);
    if (send(fd, request, (size_t)length) != length) {
        eprintf("wget: send failed\n");
        return 1;
    }
    char buffer[512];
    int total = 0;
    ssize_t count;
    while ((count = recv(fd, buffer, sizeof(buffer))) > 0) {
        (void)write(1, buffer, (size_t)count);
        total += (int)count;
    }
    (void)close(fd);
    return total > 0 ? 0 : 1;
}
