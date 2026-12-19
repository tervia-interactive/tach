#include <tach.h>
#include <tachc.h>

/* End-to-end fork/exec/wait test used by the QEMU smoke tests. */
int main(void) {
    int status = -1;
    pid_t child = fork();
    if (child < 0) {
        eprintf("forktest: fork failed\n");
        return 1;
    }
    if (child == 0) {
        char* arguments[] = {"/bin/echo", "fork-exec-ok", NULL};
        execve("/bin/echo", arguments, NULL);
        _exit(127);
    }
    if (waitpid(child, &status, 0) != child) {
        eprintf("forktest: waitpid failed\n");
        return 1;
    }
    if (status != 0) {
        eprintf("forktest: child status %d\n", status);
        return 1;
    }
    printf("forktest: ok\n");
    return 0;
}
