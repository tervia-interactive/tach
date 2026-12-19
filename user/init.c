#include <tach.h>
#include <tachc.h>

/* Start a long-lived service in the background (never waited for here). */
static void start_service(const char* path, const char* name) {
    pid_t child = fork();
    if (child < 0) return;
    if (child == 0) {
        char* arguments[] = {(char*)name, (char*)0};
        execve(path, arguments, (char* const*)0);
        _exit(127);
    }
}

int main(void) {
    puts_fd(1, "tach init: PID 1 online\n");
    start_service("/bin/bootstrapd", "bootstrapd");
    start_service("/bin/tachd", "tachd");
    start_service("/bin/compositor", "compositor");
    for (;;) {
        /* Reap service children that exited, without blocking. */
        while (waitpid(-1, 0, WNOHANG) > 0) {}
        pid_t child = fork();
        if (child < 0) {
            puts_fd(2, "init: fork failed\n");
            return 1;
        }
        if (child == 0) {
            char* argv[] = {(char*)"sh", (char*)0};
            /* -ENOENT = missing from the initrd, -ENOEXEC = ELF rejected,
             * -ENOMEM = out of memory in the loader. */
            int error = execve("/bin/sh", argv, (char* const*)0);
            printf("init: cannot execute /bin/sh (%d)\n", error);
            _exit(127);
        }
        int status = 0;
        pid_t waited = waitpid(child, &status, 0);
        if (waited < 0) {
            printf("init: waitpid failed (%d); restarting\n", (int)waited);
        } else {
            /* 139 = SIGSEGV, 127 = exec failed. Worth seeing in the log. */
            printf("init: shell exited (status %d); restarting\n", status);
        }
    }
}
