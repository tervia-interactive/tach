/* passwd(1) — troca a propria senha (ou a de outro usuario, se root).
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * passwd [usuario]
 *
 * Fluxo: pede a senha atual (verifica com auth_login quando nao e' root
 * trocando a de outro), pede a nova duas vezes, confere, e reescreve o
 * /etc/passwd com hash tach1$salt$sha256 novo (salt novo a cada troca).
 * Nao aceita senha vazia nem maior que 63 caracteres.
 */
#include <tach.h>
#include <tachc.h>

extern int passwd_change(const char* user, const char* new_password);

static void print(const char* text) { puts_fd(1, text); }
static void err(const char* text) { puts_fd(2, text); }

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
    char user[32];
    if (argc > 1) {
        strncpy(user, argv[1], sizeof(user) - 1);
        user[sizeof(user) - 1] = '\0';
    } else {
        print("passwd: changing password for current user\nlogin: ");
        read_line(0, user, sizeof(user));
    }
    if (!user[0]) {
        err("passwd: no user\n");
        return 1;
    }

    long uid = 0, gid = 0;
    char home[64], shell[32];
    if (auth_user_info(user, &uid, &gid, home, sizeof(home),
                       shell, sizeof(shell)) < 0) {
        err("passwd: unknown user\n");
        return 1;
    }

    long my_uid = getuid();
    if (my_uid != 0) {
        /* nao-root so' troca a senha propria, e precisa saber a atual */
        print("current password: ");
        char current[64];
        read_line(0, current, sizeof(current));
        print("\n");
        if (auth_login(user, current) != 0) {
            err("passwd: authentication failed\n");
            return 1;
        }
        if (uid != my_uid) {
            err("passwd: you may only change your own password\n");
            return 1;
        }
    }

    print("new password: ");
    char first[64];
    read_line(0, first, sizeof(first));
    print("\n");
    if (!first[0] || strlen(first) > 63) {
        err("passwd: password must be 1-63 characters\n");
        return 1;
    }
    print("retype new password: ");
    char second[64];
    read_line(0, second, sizeof(second));
    print("\n");
    if (strcmp(first, second) != 0) {
        err("passwd: passwords do not match\n");
        return 1;
    }

    if (passwd_change(user, first) != 0) {
        err("passwd: failed to update /etc/passwd\n");
        return 1;
    }
    print("passwd: password updated\n");
    return 0;
}
