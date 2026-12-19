#include <tach.h>
#include <tachc.h>

/* ping <a.b.c.d>: ICMP echo through the UDP/ICMP socket subset. */

static unsigned int parse_ip(const char* text, int* ok) {
    unsigned int parts[4] = {0, 0, 0, 0};
    int part = 0;
    *ok = 0;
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
    *ok = 1;
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

int main(int argc, char** argv) {
    if (argc < 2) {
        eprintf("usage: ping <a.b.c.d>\n");
        return 2;
    }
    int ok = 0;
    unsigned int address = parse_ip(argv[1], &ok);
    if (!ok) {
        eprintf("ping: invalid address: %s\n", argv[1]);
        return 2;
    }
    int fd = socket(SOCK_DGRAM, IPPROTO_ICMP);
    if (fd < 0) {
        eprintf("ping: socket failed (%d)\n", fd);
        return 1;
    }
    struct net_sockaddr target;
    target.family = AF_INET;
    target.port = 0;
    target.address = address;
    int result = connect(fd, &target);
    if (result < 0) {
        eprintf("ping: connect failed (%d)\n", result);
        return 1;
    }
    const char payload[] = "tach-ping";
    result = send(fd, payload, sizeof(payload));
    if (result < 0) {
        eprintf("ping: send failed (%d)\n", result);
        return 1;
    }
    char reply[128];
    result = recv(fd, reply, sizeof(reply));
    if (result < 0) {
        eprintf("ping: no reply (%d)\n", result);
        return 1;
    }
    printf("ping: reply from %s (%d bytes)\n", argv[1], result);
    return 0;
}
