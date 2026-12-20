/* su(1) — troca de identidade: su [usuario].
 *
 * Requer autenticacao com a senha do usuario alvo (a nao ser que o
 * chamador ja seja root — o classico "su" sem senha para root logado).
 * Executa /bin/sh com o uid/gid do alvo via setuid.
 */
#include <tach.h>
#include <tachc.h>

static void print(const char* text) { puts_fd(1, text); }

static void read_line(int fd, char* buffer, size_t capacity) {
    size_t fill = 0;
    while (fill + 1 < capacity) {
        char c;
        ssize_t got = read(fd, &c, 1);
        if (got != 1) break;
        if (c == '\n' || c == '\r') break;
        buffer[fill++] = c;
    }
    buffer[fill] = '\0';
}

int main(int argc, char** argv) {
    const char* target = argc > 1 ? argv[1] : "root";

    long uid = 0, gid = 0;
    char home[64];
    char shell[32];
    if (auth_user_info(target, &uid, &gid, home, sizeof(home),
                       shell, sizeof(shell)) < 0) {
        eprintf("su: unknown user %s\n", target);
        return 1;
    }

    uid_t me = getuid();
    if (me != 0) {
        char password[32];
        print("password: ");
        read_line(0, password, sizeof(password));
        print("\n");
        if (auth_login(target, password) != 0) {
            eprintf("su: authentication failed\n");
            return 1;
        }
    }

    if (setuid((uid_t)uid) != 0) {
        eprintf("su: setuid failed\n");
        return 1;
    }

    if (shell[0] == '\0' || strcmp(shell, "/bin/false") == 0) {
        eprintf("su: account has no usable shell\n");
        return 1;
    }
    char* sh_argv[] = {(char*)"sh", (char*)0};
    int error = execve(shell, sh_argv, (char* const*)0);
    eprintf("su: cannot exec shell (%d)\n", error);
    return 127;
}
