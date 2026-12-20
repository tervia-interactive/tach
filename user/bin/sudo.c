/* sudo(1) — executa um comando como root.
 *
 * Regra (kernel + aqui): um processo com uid 0 pode setuid para
 * qualquerthing; um processo comum precisa da senha do root
 * (auth_login("root", ...)). Depois: execve do caminho absoluto
 * pedido, com argv repassado. Exit codes: 1 auth falhou, 127 exec
 * falhou (igual ao sh).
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
    if (argc < 2) {
        eprintf("usage: sudo command [args...]\n");
        return 2;
    }

    if (getuid() != 0) {
        char password[32];
        print("password: ");
        read_line(0, password, sizeof(password));
        print("\n");
        if (auth_login("root", password) != 0) {
            eprintf("sudo: authentication failed\n");
            return 1;
        }
    }

    if (setuid(0) != 0) {
        eprintf("sudo: setuid failed\n");
        return 1;
    }

    /* Repassa o comando e os argumentos: o caminho precisa ser absoluto
     * ou resolvivel em /bin (o execve do kernel nao faz PATH). */
    const char* command = argv[1];
    char path[128];
    if (command[0] == '/') {
        strncpy(path, command, sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
    } else {
        strcpy(path, "/bin/");
        strncpy(path + 5, command, sizeof(path) - 6);
        path[sizeof(path) - 1] = '\0';
    }
    int error = execve(path, &argv[1], (char* const*)0);
    eprintf("sudo: cannot exec %s (%d)\n", path, error);
    return 127;
}
