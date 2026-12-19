#ifndef TACH_NETUTIL_H
#define TACH_NETUTIL_H

#include <tach.h>
#include <tachc.h>

static inline unsigned int netutil_parse_ip(const char* text) {
    unsigned int parts[4] = {0, 0, 0, 0};
    int part = 0;
    if (!text) return 0;
    for (const char* cursor = text; *cursor; cursor++) {
        if (*cursor >= '0' && *cursor <= '9') {
            parts[part] = parts[part] * 10u + (unsigned int)(*cursor - '0');
        } else if (*cursor == '.' && part < 3) {
            part++;
        } else {
            return 0;
        }
    }
    if (part != 3) return 0;
    for (int i = 0; i < 4; i++) if (parts[i] > 255) return 0;
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

static inline void netutil_format_ip(unsigned int address, char* out) {
    unsigned int parts[4] = {address >> 24, (address >> 16) & 255,
                             (address >> 8) & 255, address & 255};
    int position = 0;
    for (int i = 0; i < 4; i++) {
        unsigned int value = parts[i];
        char digits[4];
        int count = 0;
        do { digits[count++] = (char)('0' + value % 10); value /= 10; } while (value);
        while (count) out[position++] = digits[--count];
        out[position++] = i == 3 ? '\0' : '.';
    }
}

static inline unsigned int netutil_dns_server(void) {
    int fd = open("/proc/net/dev", O_RDONLY);
    if (fd < 0) return 0;
    char text[512];
    ssize_t count = read(fd, text, sizeof(text) - 1);
    (void)close(fd);
    if (count <= 0) return 0;
    text[count] = '\0';
    for (char* cursor = text; *cursor; cursor++) {
        if (strncmp(cursor, "dns", 3) != 0) continue;
        while (*cursor && (*cursor < '0' || *cursor > '9')) cursor++;
        return netutil_parse_ip(cursor);
    }
    return 0;
}

static inline int netutil_resolve(const char* name, unsigned int* out) {
    unsigned int server = netutil_dns_server();
    if (!server) return -1;
    int fd = socket(SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    struct net_sockaddr target = {AF_INET, 53, server};
    if (connect(fd, &target) < 0) { (void)close(fd); return -1; }

    unsigned char query[256];
    memset(query, 0, sizeof(query));
    unsigned int id = (unsigned int)getpid() & 0xFFFFu;
    query[0] = (unsigned char)(id >> 8);
    query[1] = (unsigned char)id;
    query[2] = 0x01; /* recursion desired */
    query[5] = 1;    /* one question */
    size_t length = 12;
    const char* label = name;
    while (*label) {
        const char* dot = strchr(label, '.');
        size_t size = dot ? (size_t)(dot - label) : strlen(label);
        if (!size || size > 63 || length + size + 6 > sizeof(query)) break;
        query[length++] = (unsigned char)size;
        memcpy(query + length, label, size);
        length += size;
        if (!dot) break;
        label = dot + 1;
    }
    query[length++] = 0;
    query[length++] = 0; query[length++] = 1; /* A */
    query[length++] = 0; query[length++] = 1; /* IN */
    if (send(fd, query, length) != (int)length) { (void)close(fd); return -1; }

    unsigned char reply[512];
    int received = recv(fd, reply, sizeof(reply));
    (void)close(fd);
    if (received < 12) return -1;
    int answers = (reply[6] << 8) | reply[7];
    size_t cursor = 12;
    while (cursor < (size_t)received && reply[cursor]) {
        if ((reply[cursor] & 0xC0) == 0xC0) { cursor += 2; break; }
        cursor += (size_t)reply[cursor] + 1;
    }
    if (cursor < (size_t)received && reply[cursor] == 0) cursor++;
    cursor += 4; /* qtype + qclass */
    for (int answer = 0; answer < answers && cursor + 12 <= (size_t)received;
         answer++) {
        if ((reply[cursor] & 0xC0) == 0xC0) {
            cursor += 2;
        } else {
            while (cursor < (size_t)received && reply[cursor])
                cursor += (size_t)reply[cursor] + 1;
            cursor++;
        }
        if (cursor + 10 > (size_t)received) return -1;
        unsigned int type = (reply[cursor] << 8) | reply[cursor + 1];
        unsigned int size = (reply[cursor + 8] << 8) | reply[cursor + 9];
        cursor += 10;
        if (cursor + size > (size_t)received) return -1;
        if (type == 1 && size == 4) {
            *out = ((unsigned int)reply[cursor] << 24) |
                   ((unsigned int)reply[cursor + 1] << 16) |
                   ((unsigned int)reply[cursor + 2] << 8) |
                   reply[cursor + 3];
            return 0;
        }
        cursor += size;
    }
    return -1;
}

#endif
