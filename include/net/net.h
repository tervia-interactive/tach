/* tach - IPv4 network stack and socket layer */
#ifndef _NET_NET_H
#define _NET_NET_H

#include <kernel/types.h>

#define NET_AF_INET 2
#define NET_SOCK_STREAM 1
#define NET_SOCK_DGRAM 2
#define NET_IPPROTO_ICMP 1
#define NET_IPPROTO_TCP 6
#define NET_IPPROTO_UDP 17

/* Layout shared with userland (user/include/tach.h). */
struct net_sockaddr {
    uint16_t family;
    uint16_t port;    /* host order */
    uint32_t address; /* IPv4 in host order (10.0.2.15 == 10<<24|...) */
};

struct net_config {
    uint32_t address;
    uint32_t mask;
    uint32_t gateway;
    uint32_t dns;
    uint8_t mac[6];
    bool configured;
};

/* virtio-net must be initialized first. Runs the DHCP client (synchronously,
 * bounded) and initializes the socket table. 0 or -errno. */
int net_init(void);
/* Processes every frame the NIC has queued. */
void net_poll(void);
struct net_config* net_config_get(void);
/* "a.b.c.d" into buffer; returns buffer. */
const char* net_format_ip(uint32_t address, char* buffer, size_t capacity);
/* Parses "a.b.c.d"; returns the host-order address (0.0.0.0 on error). */
uint32_t net_parse_ip(const char* text);

/* BSD-style subset over file descriptors. */
int net_socket(int type, int protocol);
int net_bind(int fd, const struct net_sockaddr* address);
int net_connect(int fd, const struct net_sockaddr* address);
int net_send(int fd, const void* data, size_t length);
int net_recv(int fd, void* data, size_t length);

#endif /* _NET_NET_H */
