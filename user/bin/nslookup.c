#include <tach.h>
#include <tachc.h>
#include "netutil.h"

/* nslookup <name>: A record query through the DHCP-provided DNS server. */
int main(int argc, char** argv) {
    if (argc < 2) {
        eprintf("usage: nslookup <name>\n");
        return 2;
    }
    unsigned int address = 0;
    if (netutil_resolve(argv[1], &address) < 0) {
        eprintf("nslookup: cannot resolve %s\n", argv[1]);
        return 1;
    }
    char text[16];
    netutil_format_ip(address, text);
    printf("%s: %s\n", argv[1], text);
    return 0;
}
