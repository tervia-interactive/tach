#include <tach.h>
#include <tachc.h>

/* tcptest: conecta em 10.0.2.2:4444 (host via slirp), envia e recebe. */
int main(void) {
    int fd = socket(SOCK_STREAM, 0);
    if (fd < 0) {
        eprintf("tcptest: socket failed (%d)\n", fd);
        return 1;
    }
    struct net_sockaddr target;
    target.family = AF_INET;
    target.port = 4444;
    target.address = (10u << 24) | (2u << 8) | 2u;
    int result = connect(fd, &target);
    if (result < 0) {
        eprintf("tcptest: connect failed (%d)\n", result);
        return 1;
    }
    const char message[] = "hello-tcp";
    result = send(fd, message, sizeof(message));
    if (result < 0) {
        eprintf("tcptest: send failed (%d)\n", result);
        return 1;
    }
    char reply[64];
    result = recv(fd, reply, sizeof(reply));
    if (result < 0) {
        eprintf("tcptest: recv failed (%d)\n", result);
        return 1;
    }
    printf("tcptest: ok (%d bytes)\n", result);
    return 0;
}
