/* login(1) — autentica contra /etc/passwd e executa o shell do usuario.
 *
 * Fluxo: pergunta usuario, senha, auth_login() contra /etc/passwd,
 * setuid(uid do usuario) e execve do shell registrado. O init pode
 * substituir o respawn do shell por este binario para exigir login
 * antes do primeiro prompt.
 */
#include <tach.h>
#include <tachc.h>

static void print(const char* text) { puts_fd(1, text); }

/* Le uma linha do fd (sem eco local: o tty e quem ecoa). */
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

int main(void) {
    char user[32];
    char password[32];

    print("tach login\n");
    print("login: ");
    read_line(0, user, sizeof(user));
    print("password: ");
    read_line(0, password, sizeof(password));
    print("\n");

    if (auth_login(user, password) != 0) {
        eprintf("login: authentication failed\n");
        return 1;
    }

    long uid = 0, gid = 0;
    char home[64];
    char shell[32];
    if (auth_user_info(user, &uid, &gid, home, sizeof(home),
                       shell, sizeof(shell)) < 0) {
        eprintf("login: no passwd entry\n");
        return 1;
    }

    if (setuid((uid_t)uid) != 0) {
        eprintf("login: setuid failed\n");
        return 1;
    }

    if (shell[0] == '\0' || strcmp(shell, "/bin/false") == 0) {
        eprintf("login: account has no usable shell\n");
        return 1;
    }

    print("welcome, ");
    print(user);
    print("\n");
    char* sh_argv[] = {(char*)"sh", (char*)0};
    int error = execve(shell, sh_argv, (char* const*)0);
    eprintf("login: cannot exec shell (%d)\n", error);
    return 127;
}
