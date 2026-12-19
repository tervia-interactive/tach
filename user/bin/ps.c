#include <tach.h>
#include <tachc.h>

/* ps: imprime a tabela de processos do kernel (/proc/ps). */
int main(void) {
    int fd = open("/proc/ps", O_RDONLY);
    if (fd < 0) {
        eprintf("ps: cannot open /proc/ps\n");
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
