/* useradd(1) — cria um usuario novo no /etc/passwd.
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * useradd [-u uid] [-g gid] [-p senha] [-h home] [-s shell] nome
 *
 * Apenas root cria usuarios. A senha (se dada por -p; inseguro para
 * producao, e' o padrao do useradd real com --password) ja entra com
 * hash tach1$salt$sha256 e salt novo; sem -p a conta nasce travada
 * (senha aleatoria desconhecida) e se destrava com passwd(1).
 */
#include <tach.h>
#include <tachc.h>

extern int useradd(const char* user, long uid, long gid,
                  const char* password, const char* home, const char* shell);

static void err(const char* text) { puts_fd(2, text); }

int main(int argc, char** argv) {
    if (getuid() != 0) {
        err("useradd: only root can add users\n");
        return 1;
    }
    const char* name = NULL;
    long uid = -1, gid = -1;
    const char* password = NULL;
    const char* home = NULL;
    const char* shell = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-u") == 0 && i + 1 < argc) {
            uid = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-g") == 0 && i + 1 < argc) {
            gid = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            password = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 && i + 1 < argc) {
            home = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            shell = argv[++i];
        } else if (argv[i][0] != '-') {
            name = argv[i];
        } else {
            err("usage: useradd [-u uid] [-g gid] [-p password] "
                "[-h home] [-s shell] name\n");
            return 2;
        }
    }
    if (!name) {
        err("usage: useradd [-u uid] [-g gid] [-p password] "
            "[-h home] [-s shell] name\n");
        return 2;
    }
    if (uid < 0) uid = 100;              /* primeiro uid livre padrao */
    if (gid < 0) gid = uid;
    if (!home) {
        static char homebuf[96];
        snprintf(homebuf, sizeof(homebuf), "/home/%s", name);
        home = homebuf;
    }
    if (useradd(name, uid, gid, password, home,
                shell ? shell : "/bin/sh") != 0) {
        err("useradd: failed (user exists or /etc/passwd unwritable)\n");
        return 1;
    }
    puts_fd(1, "useradd: user created\n");
    return 0;
}
