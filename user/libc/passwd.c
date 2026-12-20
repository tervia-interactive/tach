/* passwd.c - leitura de /etc/passwd e verificacao de senha.
 *
 * Formato (um usuario por linha, '#' comeca comentario):
 *   nome:hash:uid:gid:gecos:pasta:shell
 * O hash e o deslocamento por caractere com sal por posicao:
 *   hash[i] = (senha[i] + 9 + (i*3)%23) & 0x7f
 * (o mesmo calculo que gerou as entradas em etc/passwd). Simples e
 * deterministico; suficiente para um OS de hobby sem biblioteca de hash.
 */
#include <tach.h>

#define PASSWD_LINE 192

struct passwd_entry {
    char name[32];
    char hash[32];
    long uid, gid;
    char gecos[48];
    char home[64];
    char shell[32];
};

/* Calcula o hash de `password` em `out` (capacidade >= strlen+1). */
static void passwd_hash(const char* password, char* out) {
    size_t i = 0;
    for (; password[i]; i++) {
        char c = (char)((password[i] + 9 + (i * 3) % 23) & 0x7f);
        if (c == ':' || c == '\n' || c == '\0') c = '?';
        out[i] = c;
    }
    out[i] = '\0';
}

/* Comparacao de tamanho fixo: percorre ambos ate o fim e conta diferencas
 * (nao sai no primeiro byte errado, evita timing simples por posicao). */
static int passwd_eq(const char* stored, const char* computed) {
    size_t diff = 0;
    size_t i = 0;
    for (; stored[i] && computed[i]; i++)
        if (stored[i] != computed[i]) diff++;
    return stored[i] == computed[i] && diff == 0;
}

/* Faz parse de uma linha nos campos de `e`; 0 se tem nome e uid validos. */
static int passwd_parse_line(const char* line, struct passwd_entry* e) {
    memset(e, 0, sizeof(*e));
    const char* cursor = line;
    char* strings[7] = { e->name, e->hash, NULL, NULL, e->gecos,
                          e->home, e->shell };
    size_t capacities[7] = {
        sizeof(e->name), sizeof(e->hash), 0, 0, sizeof(e->gecos),
        sizeof(e->home), sizeof(e->shell)
    };
    for (int field = 0; field < 7; field++) {
        char* dest = strings[field];
        size_t capacity = capacities[field];
        long* number = field == 2 ? &e->uid : field == 3 ? &e->gid : NULL;
        size_t used = 0;
        while (*cursor && *cursor != ':' && *cursor != '\n') {
            if (number) *number = *number * 10 + (*cursor - '0');
            if (dest && used + 1 < capacity) dest[used++] = *cursor;
            cursor++;
        }
        if (dest) dest[used] = '\0';
        if (*cursor == ':') cursor++;
    }
    return e->name[0] && e->uid >= 0 ? 0 : -1;
}

/* Procura `user` no /etc/passwd; 0 achou (entry preenchido). */
static int passwd_lookup(const char* user, struct passwd_entry* entry) {
    int fd = open("/etc/passwd", 0 /* O_RDONLY */);
    if (fd < 0) return -1;
    char buffer[1024];
    size_t fill = 0;
    int found = -1;
    for (;;) {
        ssize_t got = read(fd, buffer + fill, sizeof(buffer) - 1 - fill);
        if (got > 0) fill += (size_t)got;
        buffer[fill] = '\0';
        char* start = buffer;
        while (fill) {
            char* newline = strchr(start, '\n');
            if (!newline) break;
            *newline = '\0';
            if (start[0] != '#' &&
                passwd_parse_line(start, entry) == 0 &&
                strcmp(entry->name, user) == 0) {
                found = 0;
                goto done;
            }
            start = newline + 1;
        }
        size_t consumed = (size_t)(start - buffer);
        if (consumed) {
            memmove(buffer, start, fill - consumed);
            fill -= consumed;
        }
        if (got <= 0) break;              /* EOF sem mais linhas */
    }
done:
    close(fd);
    return found;
}

/* Verifica usuario+senha contra /etc/passwd. 0 = autenticado. */
int auth_login(const char* user, const char* password) {
    struct passwd_entry entry;
    if (passwd_lookup(user, &entry) < 0) return -1;
    char computed[sizeof(entry.hash)];
    passwd_hash(password, computed);
    return passwd_eq(entry.hash, computed) ? 0 : -1;
}

/* Devolve uid/gid/home/shell do usuario; 0 achou. */
int auth_user_info(const char* user, long* uid, long* gid,
                   char* home, size_t home_capacity,
                   char* shell, size_t shell_capacity) {
    struct passwd_entry entry;
    if (passwd_lookup(user, &entry) < 0) return -1;
    if (uid) *uid = entry.uid;
    if (gid) *gid = entry.gid;
    if (home) {
        strncpy(home, entry.home, home_capacity - 1);
        home[home_capacity - 1] = '\0';
    }
    if (shell) {
        strncpy(shell, entry.shell, shell_capacity - 1);
        shell[shell_capacity - 1] = '\0';
    }
    return 0;
}
