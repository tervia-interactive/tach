#include <tach.h>

/* ifconfig: mostra a configuração de rede reportada pelo kernel. */
int main(void) {
    int fd = open("/proc/net/dev", O_RDONLY);
    if (fd < 0) {
        puts_fd(2, "ifconfig: cannot open /proc/net/dev\n");
        return 1;
    }
    char buffer[512];
    ssize_t count;
    while ((count = read(fd, buffer, sizeof(buffer))) > 0) {
        if (write(1, buffer, (size_t)count) != count) break;
    }
    (void)close(fd);
    return 0;
}
