/*
 * net/net.c - Ethernet/ARP/IPv4/ICMP/UDP, DHCP client and a socket subset
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Synchronous stack: frames are drained from virtio-net on demand, so no
 * background thread is needed. Sockets are ordinary VFS vnodes, which makes
 * them usable with read/write and with kqueue's EVFILT_READ/WRITE.
 */
#include <net/net.h>
#include <net/net_parse.h>
#include <drivers/net/virtio_net.h>
#include <fs/vfs.h>
#include <hal/time.h>
#include <kernel/errno.h>
#include <kernel/klog.h>
#include <kernel/string.h>
#include <proc/fd.h>
#include <proc/process.h>
#include <proc/scheduler.h>

#define NET_MAX_SOCKETS 16
#define NET_SOCKET_QUEUE 4
#define NET_SOCKET_PACKET 512
#define NET_ARP_ENTRIES 8
#define NET_FRAME_MAX 1514
#define DHCP_CLIENT_PORT 68
#define DHCP_SERVER_PORT 67
#define DHCP_MAGIC 0x63825363u

static const uint8_t g_broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

struct arp_entry {
    uint32_t address;
    uint8_t mac[6];
    bool valid;
};

struct net_socket {
    bool used;
    int type;
    int protocol;
    uint16_t local_port;
    uint16_t remote_port;
    uint32_t local_address;
    uint32_t remote_address;
    bool connected;
    uint16_t icmp_id;
    uint16_t icmp_sequence;
    uint8_t tcp_state;
    uint32_t tcp_send_seq;
    uint32_t tcp_recv_seq;
    bool tcp_fin;
    struct vnode vnode;
    uint8_t rx[NET_SOCKET_QUEUE][NET_SOCKET_PACKET];
    uint16_t rx_length[NET_SOCKET_QUEUE];
    uint8_t rx_head;
    uint8_t rx_tail;
};

static struct net_config g_config;
static struct arp_entry g_arp[NET_ARP_ENTRIES];
static struct net_socket g_sockets[NET_MAX_SOCKETS];
static uint16_t g_ip_identifier;
static int g_net_busy;
static uint8_t g_frame[NET_FRAME_MAX];
static uint8_t g_payload[NET_FRAME_MAX];
static uint8_t g_packet[NET_FRAME_MAX];

/* ------------------------------------------------------------------ helpers */

static uint16_t read_be16(const uint8_t* data) {
    return (uint16_t)((data[0] << 8) | data[1]);
}

static uint32_t read_be32(const uint8_t* data) {
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static void write_be16(uint8_t* data, uint16_t value) {
    data[0] = (uint8_t)(value >> 8);
    data[1] = (uint8_t)value;
}

static void write_be32(uint8_t* data, uint32_t value) {
    data[0] = (uint8_t)(value >> 24);
    data[1] = (uint8_t)(value >> 16);
    data[2] = (uint8_t)(value >> 8);
    data[3] = (uint8_t)value;
}

static void net_enter(void) {
    while (__sync_lock_test_and_set(&g_net_busy, 1)) scheduler_yield();
}

static void net_leave(void) {
    __sync_lock_release(&g_net_busy);
}

const char* net_format_ip(uint32_t address, char* buffer, size_t capacity) {
    if (!buffer || capacity < 16) return "";
    unsigned a = (address >> 24) & 0xFF;
    unsigned b = (address >> 16) & 0xFF;
    unsigned c = (address >> 8) & 0xFF;
    unsigned d = address & 0xFF;
    /* Manual formatting: no 64-bit division helpers in freestanding code. */
    char digits[16];
    size_t position = 0;
    unsigned parts[4] = {a, b, c, d};
    for (int i = 0; i < 4; i++) {
        unsigned value = parts[i];
        size_t count = 0;
        do { digits[count++] = (char)('0' + value % 10); value /= 10; } while (value);
        while (count) buffer[position++] = digits[--count];
        if (i != 3) buffer[position++] = '.';
    }
    buffer[position] = '\0';
    return buffer;
}

uint32_t net_parse_ip(const char* text) {
    if (!text) return 0;
    uint32_t parts[4] = {0, 0, 0, 0};
    int part = 0;
    for (const char* cursor = text; *cursor && part < 4; cursor++) {
        if (*cursor >= '0' && *cursor <= '9') {
            parts[part] = parts[part] * 10u + (uint32_t)(*cursor - '0');
        } else if (*cursor == '.') {
            part++;
        } else {
            return 0;
        }
    }
    if (part != 3) return 0;
    for (int i = 0; i < 4; i++) if (parts[i] > 255) return 0;
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

struct net_config* net_config_get(void) { return &g_config; }

/* --------------------------------------------------------------- Ethernet */

static int eth_send(const uint8_t* destination, uint16_t type,
                    const void* payload, size_t length) {
    if (length > NET_FRAME_MAX - NET_ETH_HEADER_SIZE) return -E2BIG;
    memcpy(g_frame, destination, 6);
    memcpy(g_frame + 6, g_config.mac, 6);
    write_be16(g_frame + 12, type);
    memcpy(g_frame + NET_ETH_HEADER_SIZE, payload, length);
    return virtio_net_send(g_frame, NET_ETH_HEADER_SIZE + length);
}

/* --------------------------------------------------------------------- ARP */

static void arp_store(uint32_t address, const uint8_t* mac) {
    size_t free_slot = NET_ARP_ENTRIES;
    for (size_t i = 0; i < NET_ARP_ENTRIES; i++) {
        if (g_arp[i].valid && g_arp[i].address == address) {
            memcpy(g_arp[i].mac, mac, 6);
            return;
        }
        if (!g_arp[i].valid && free_slot == NET_ARP_ENTRIES) free_slot = i;
    }
    if (free_slot == NET_ARP_ENTRIES) free_slot = 0;
    g_arp[free_slot].address = address;
    memcpy(g_arp[free_slot].mac, mac, 6);
    g_arp[free_slot].valid = true;
}

static bool arp_lookup(uint32_t address, uint8_t* mac) {
    for (size_t i = 0; i < NET_ARP_ENTRIES; i++) {
        if (!g_arp[i].valid || g_arp[i].address != address) continue;
        memcpy(mac, g_arp[i].mac, 6);
        return true;
    }
    return false;
}

static int arp_send(uint16_t operation, const uint8_t* destination_mac,
                    uint32_t target_address) {
    uint8_t arp[28];
    write_be16(arp + 0, 1);                      /* Ethernet */
    write_be16(arp + 2, NET_ETHERTYPE_IPV4);     /* IPv4 */
    arp[4] = 6;
    arp[5] = 4;
    write_be16(arp + 6, operation);
    memcpy(arp + 8, g_config.mac, 6);
    write_be32(arp + 14, g_config.address);
    memcpy(arp + 18, destination_mac, 6);
    write_be32(arp + 24, target_address);
    return eth_send(destination_mac, NET_ETHERTYPE_ARP, arp, sizeof(arp));
}

/* ------------------------------------------------------------- IPv4 e UDP */

static int ip_send_raw(uint32_t source, uint32_t destination,
                       const uint8_t* mac, uint8_t protocol,
                       const void* payload, size_t length) {
    if (length > NET_FRAME_MAX - NET_ETH_HEADER_SIZE - 20) return -E2BIG;
    memset(g_packet, 0, 20);
    g_packet[0] = 0x45;
    write_be16(g_packet + 2, (uint16_t)(20 + length));
    write_be16(g_packet + 4, ++g_ip_identifier);
    write_be16(g_packet + 6, 0x4000); /* don't fragment */
    g_packet[8] = 64;
    g_packet[9] = protocol;
    write_be32(g_packet + 12, source);
    write_be32(g_packet + 16, destination);
    write_be16(g_packet + 10, net_checksum(g_packet, 20));
    memcpy(g_packet + 20, payload, length);
    return eth_send(mac, NET_ETHERTYPE_IPV4, g_packet, 20 + length);
}

static int ip_send(uint32_t destination, uint8_t protocol, const void* payload,
                   size_t length) {
    uint8_t mac[6];
    uint32_t next_hop = destination;
    if (g_config.mask && (destination & g_config.mask) !=
                         (g_config.address & g_config.mask) && g_config.gateway)
        next_hop = g_config.gateway;
    if (!arp_lookup(next_hop, mac)) {
        (void)arp_send(1, g_broadcast, next_hop);
        for (int attempt = 0; attempt < 50; attempt++) {
            net_poll();
            if (arp_lookup(next_hop, mac)) break;
            hal_timer_sleep(10);
        }
        if (!arp_lookup(next_hop, mac)) return -ENODEV;
    }
    return ip_send_raw(g_config.address, destination, mac, protocol, payload,
                       length);
}

static int udp_send(uint16_t source_port, uint32_t destination,
                    uint16_t destination_port, const void* data,
                    size_t length) {
    if (length > NET_FRAME_MAX - 20 - 8 - NET_ETH_HEADER_SIZE) return -E2BIG;
    write_be16(g_payload + 0, source_port);
    write_be16(g_payload + 2, destination_port);
    write_be16(g_payload + 4, (uint16_t)(8 + length));
    write_be16(g_payload + 6, 0); /* checksum optional for IPv4 */
    memcpy(g_payload + 8, data, length);
    return ip_send(destination, NET_IPPROTO_UDP, g_payload, 8 + length);
}

/* ---------------------------------------------------------------- sockets */

static struct net_socket* socket_from_fd(int fd) {
    struct process* process = process_get_current();
    if (!process || !process->fds) return NULL;
    struct fd_entry* entry = fd_get(process->fds, fd);
    if (!entry || !entry->vnode || entry->vnode->data == NULL) return NULL;
    return (struct net_socket*)entry->vnode->data;
}

static void socket_enqueue(struct net_socket* socket, const void* data,
                           size_t length) {
    uint8_t next = (uint8_t)((socket->rx_tail + 1) % NET_SOCKET_QUEUE);
    if (next == socket->rx_head) return; /* full: drop */
    if (length > NET_SOCKET_PACKET) length = NET_SOCKET_PACKET;
    memcpy(socket->rx[socket->rx_tail], data, length);
    socket->rx_length[socket->rx_tail] = (uint16_t)length;
    socket->rx_tail = next;
}

static ssize_t socket_dequeue(struct net_socket* socket, void* data,
                              size_t length) {
    if (socket->rx_head == socket->rx_tail) return -EAGAIN;
    size_t available = socket->rx_length[socket->rx_head];
    if (length > available) length = available;
    memcpy(data, socket->rx[socket->rx_head], length);
    socket->rx_head = (uint8_t)((socket->rx_head + 1) % NET_SOCKET_QUEUE);
    return (ssize_t)length;
}

static struct net_socket* socket_by_port(uint16_t port, int protocol) {
    for (size_t i = 0; i < NET_MAX_SOCKETS; i++) {
        struct net_socket* socket = &g_sockets[i];
        if (!socket->used || socket->local_port != port) continue;
        if (protocol && socket->protocol != protocol) continue;
        return socket;
    }
    return NULL;
}

static struct net_socket* socket_by_icmp_id(uint16_t id) {
    for (size_t i = 0; i < NET_MAX_SOCKETS; i++) {
        if (g_sockets[i].used && g_sockets[i].protocol == NET_IPPROTO_ICMP &&
            g_sockets[i].icmp_id == id)
            return &g_sockets[i];
    }
    return NULL;
}

static int tcp_send(struct net_socket* socket, uint8_t flags,
                    const void* data, size_t length) {
    uint8_t segment[NET_FRAME_MAX];
    size_t header = 20;
    if (!socket || header + length > sizeof(segment)) return -E2BIG;
    memset(segment, 0, header);
    write_be16(segment + 0, socket->local_port);
    write_be16(segment + 2, socket->remote_port);
    write_be32(segment + 4, socket->tcp_send_seq);
    write_be32(segment + 8, socket->tcp_recv_seq);
    segment[12] = (uint8_t)((header / 4) << 4);
    segment[13] = flags;
    write_be16(segment + 14, 4096); /* receive window */
    if (length) memcpy(segment + header, data, length);
    write_be16(segment + 16,
               net_tcp_checksum(g_config.address, socket->remote_address,
                                segment, header + length));
    return ip_send(socket->remote_address, NET_IPPROTO_TCP, segment,
                   header + length);
}

static int socket_poll(struct vnode* vnode) {
    struct net_socket* socket = vnode ? (struct net_socket*)vnode->data : NULL;
    if (!socket) return 0;
    return socket->rx_head != socket->rx_tail ? VFS_POLLIN : 0;
}

static int socket_open(struct vnode* vnode, int flags) {
    (void)vnode; (void)flags;
    return 0;
}

static int socket_close(struct vnode* vnode) {
    struct net_socket* socket = vnode ? (struct net_socket*)vnode->data : NULL;
    if (!socket) return 0;
    if (socket->protocol == NET_IPPROTO_TCP &&
        socket->tcp_state == NET_TCP_ESTABLISHED) {
        (void)tcp_send(socket, NET_TCP_FIN | NET_TCP_ACK, NULL, 0);
        socket->tcp_send_seq++;
        socket->tcp_state = net_tcp_next_state(socket->tcp_state,
                                               NET_TCP_EVENT_CLOSE);
    }
    socket->used = false;
    return 0;
}

static ssize_t socket_read(struct vnode* vnode, void* buffer, size_t count,
                           int64_t offset) {
    (void)offset;
    struct net_socket* socket = vnode ? (struct net_socket*)vnode->data : NULL;
    if (!socket || !buffer) return -EINVAL;
    net_poll();
    return socket_dequeue(socket, buffer, count);
}

static int socket_send_data(struct net_socket* socket, const void* data,
                            size_t length) {
    if (!socket || !data) return -EINVAL;
    if (!socket->connected) return -EINVAL;
    net_enter();
    int result;
    if (socket->protocol == NET_IPPROTO_TCP) {
        if (socket->tcp_state != NET_TCP_ESTABLISHED) {
            net_leave();
            return -EINVAL;
        }
        result = tcp_send(socket, NET_TCP_PSH | NET_TCP_ACK, data, length);
        if (result == 0) socket->tcp_send_seq += (uint32_t)length;
    } else if (socket->protocol == NET_IPPROTO_ICMP) {
        uint8_t icmp[NET_FRAME_MAX];
        size_t total = 8 + length;
        if (total > sizeof(icmp)) { net_leave(); return -E2BIG; }
        icmp[0] = 8; /* echo request */
        icmp[1] = 0;
        write_be16(icmp + 4, socket->icmp_id);
        write_be16(icmp + 6, ++socket->icmp_sequence);
        memcpy(icmp + 8, data, length);
        write_be16(icmp + 2, net_checksum(icmp, total));
        result = ip_send(socket->remote_address, NET_IPPROTO_ICMP, icmp, total);
    } else {
        result = udp_send(socket->local_port, socket->remote_address,
                          socket->remote_port, data, length);
    }
    net_leave();
    return result;
}

static ssize_t socket_write(struct vnode* vnode, const void* buffer,
                            size_t count, int64_t offset) {
    (void)offset;
    struct net_socket* socket = vnode ? (struct net_socket*)vnode->data : NULL;
    if (!socket || !buffer) return -EINVAL;
    int result = socket_send_data(socket, buffer, count);
    return result < 0 ? result : (ssize_t)count;
}

static struct vnode_ops g_socket_ops = {
    .open = socket_open, .close = socket_close,
    .read = socket_read, .write = socket_write, .poll = socket_poll
};

int net_socket(int type, int protocol) {
    struct process* process = process_get_current();
    if (!process || !process->fds) return -ESRCH;
    if (type != NET_SOCK_DGRAM && type != NET_SOCK_STREAM) return -ENOTSUP;
    if (protocol == 0)
        protocol = type == NET_SOCK_STREAM ? NET_IPPROTO_TCP
                                           : NET_IPPROTO_UDP;
    if (type == NET_SOCK_STREAM && protocol != NET_IPPROTO_TCP)
        return -ENOTSUP;
    if (type == NET_SOCK_DGRAM && protocol != NET_IPPROTO_UDP &&
        protocol != NET_IPPROTO_ICMP)
        return -ENOTSUP;
    for (size_t i = 0; i < NET_MAX_SOCKETS; i++) {
        struct net_socket* socket = &g_sockets[i];
        if (socket->used) continue;
        memset(socket, 0, sizeof(*socket));
        socket->used = true;
        socket->type = type;
        socket->protocol = protocol;
        socket->local_address = g_config.address;
        socket->icmp_id = (uint16_t)(0x4000u + i);
        socket->vnode.type = VNODE_CHAR;
        socket->vnode.name = "socket";
        socket->vnode.data = socket;
        socket->vnode.ops = &g_socket_ops;
        socket->vnode.refcount = 1;
        int fd = fd_alloc(process->fds, &socket->vnode, O_RDWR);
        if (fd < 0) socket->used = false;
        return fd;
    }
    return -EMFILE;
}

int net_bind(int fd, const struct net_sockaddr* address) {
    struct net_socket* socket = socket_from_fd(fd);
    if (!socket || !address) return -EBADF;
    if (address->family != NET_AF_INET) return -ENOTSUP;
    socket->local_port = address->port;
    if (address->address) socket->local_address = address->address;
    return 0;
}

int net_connect(int fd, const struct net_sockaddr* address) {
    struct net_socket* socket = socket_from_fd(fd);
    if (!socket || !address) return -EBADF;
    if (address->family != NET_AF_INET) return -ENOTSUP;
    socket->remote_port = address->port;
    socket->remote_address = address->address;
    if (!socket->local_port)
        socket->local_port = (uint16_t)(49152u + (uint16_t)(socket - g_sockets));
    if (socket->protocol == NET_IPPROTO_TCP) {
        socket->tcp_send_seq = 0x12345678u ^ (uint32_t)hal_timer_get_ticks() ^
                               (uint32_t)(socket - g_sockets);
        socket->tcp_recv_seq = 0;
        socket->tcp_state = net_tcp_next_state(NET_TCP_CLOSED,
                                               NET_TCP_EVENT_ACTIVE_OPEN);
        net_enter();
        int result = tcp_send(socket, NET_TCP_SYN, NULL, 0);
        if (result == 0) socket->tcp_send_seq++;
        for (int attempt = 0; result == 0 && attempt < 300; attempt++) {
            if (socket->tcp_state == NET_TCP_ESTABLISHED) break;
            net_poll();
            if (socket->tcp_state == NET_TCP_ESTABLISHED) break;
            hal_timer_sleep(10);
        }
        net_leave();
        if (result < 0) return result;
        if (socket->tcp_state != NET_TCP_ESTABLISHED) return -ETIMEOUT;
    }
    socket->connected = true;
    return 0;
}

int net_send(int fd, const void* data, size_t length) {
    struct net_socket* socket = socket_from_fd(fd);
    if (!socket) return -EBADF;
    return socket_send_data(socket, data, length);
}

int net_recv(int fd, void* data, size_t length) {
    struct net_socket* socket = socket_from_fd(fd);
    if (!socket || !data) return -EBADF;
    for (int attempt = 0; attempt < 500; attempt++) {
        ssize_t got = socket_dequeue(socket, data, length);
        if (got >= 0) return (int)got;
        if (socket->protocol == NET_IPPROTO_TCP && socket->tcp_fin)
            return 0; /* peer closed the connection */
        net_poll();
        got = socket_dequeue(socket, data, length);
        if (got >= 0) return (int)got;
        hal_timer_sleep(10);
    }
    return -ETIMEOUT;
}

/* ------------------------------------------------------ incoming frames */

static void handle_udp(const uint8_t* payload, size_t length) {
    if (length < 8) return;
    uint16_t destination_port = read_be16(payload + 2);
    size_t data_length = read_be16(payload + 4);
    if (data_length < 8 || data_length > length) data_length = length;
    struct net_socket* socket = socket_by_port(destination_port,
                                                NET_IPPROTO_UDP);
    if (socket) socket_enqueue(socket, payload + 8, data_length - 8);
}

static void handle_icmp(const uint8_t* payload, size_t length) {
    if (length < 8 || payload[0] != 0) return; /* echo reply only */
    struct net_socket* socket = socket_by_icmp_id(read_be16(payload + 4));
    if (socket) socket_enqueue(socket, payload + 8, length - 8);
}

static void handle_tcp(const uint8_t* payload, size_t length, uint32_t source) {
    if (length < 20) return;
    uint16_t destination_port = read_be16(payload + 2);
    uint32_t sequence = read_be32(payload + 4);
    uint32_t acknowledgement = read_be32(payload + 8);
    uint8_t flags = payload[13];
    size_t header = (size_t)(payload[12] >> 4) * 4;
    if (header < 20 || header > length) return;
    struct net_socket* socket = socket_by_port(destination_port,
                                                NET_IPPROTO_TCP);
    if (!socket || socket->remote_address != source) return;

    if (flags & NET_TCP_RST) {
        socket->tcp_state = net_tcp_next_state(socket->tcp_state,
                                               NET_TCP_EVENT_RESET);
        socket->tcp_fin = true;
        return;
    }
    if ((flags & (NET_TCP_SYN | NET_TCP_ACK)) ==
        (NET_TCP_SYN | NET_TCP_ACK) &&
        socket->tcp_state == NET_TCP_SYN_SENT) {
        socket->tcp_recv_seq = sequence + 1;
        socket->tcp_send_seq = acknowledgement;
        socket->tcp_state = net_tcp_next_state(socket->tcp_state,
                                               NET_TCP_EVENT_SYN_ACK);
        (void)tcp_send(socket, NET_TCP_ACK, NULL, 0);
        return;
    }
    if (!(flags & NET_TCP_ACK)) return;
    size_t data_length = length - header;
    if (data_length && sequence == socket->tcp_recv_seq) {
        socket_enqueue(socket, payload + header, data_length);
        socket->tcp_recv_seq += (uint32_t)data_length;
        (void)tcp_send(socket, NET_TCP_ACK, NULL, 0);
    }
    if (flags & NET_TCP_FIN) {
        socket->tcp_recv_seq++;
        (void)tcp_send(socket, NET_TCP_ACK, NULL, 0);
        socket->tcp_state = net_tcp_next_state(socket->tcp_state,
                                               NET_TCP_EVENT_FIN);
        socket->tcp_fin = true;
    }
}

static void handle_ipv4(const uint8_t* frame, size_t length) {
    uint8_t protocol;
    uint32_t source, destination;
    const uint8_t* payload;
    size_t payload_length;
    if (net_parse_ipv4(frame, length, &protocol, &source, &destination,
                       &payload, &payload_length) < 0)
        return;
    if (g_config.address && destination != g_config.address &&
        destination != 0xFFFFFFFFu)
        return;
    if (protocol == NET_IPPROTO_UDP) handle_udp(payload, payload_length);
    else if (protocol == NET_IPPROTO_ICMP) handle_icmp(payload, payload_length);
    else if (protocol == NET_IPPROTO_TCP) handle_tcp(payload, payload_length,
                                                      source);
}

static void handle_arp(const uint8_t* frame, size_t length) {
    uint16_t operation;
    uint32_t sender_ip, target_ip;
    const uint8_t* sender_mac;
    if (net_parse_arp(frame, length, &operation, &sender_ip, &sender_mac,
                      &target_ip) < 0)
        return;
    arp_store(sender_ip, sender_mac);
    if (operation == 1 && g_config.address && target_ip == g_config.address) {
        uint8_t reply[28];
        write_be16(reply + 0, 1);
        write_be16(reply + 2, NET_ETHERTYPE_IPV4);
        reply[4] = 6;
        reply[5] = 4;
        write_be16(reply + 6, 2);
        memcpy(reply + 8, g_config.mac, 6);
        write_be32(reply + 14, g_config.address);
        memcpy(reply + 18, sender_mac, 6);
        write_be32(reply + 24, sender_ip);
        (void)eth_send(sender_mac, NET_ETHERTYPE_ARP, reply, sizeof(reply));
    }
}

static void net_process(const uint8_t* frame, size_t length) {
    if (length < NET_ETH_HEADER_SIZE) return;
    uint16_t type = read_be16(frame + 12);
    if (type == NET_ETHERTYPE_ARP) handle_arp(frame, length);
    else if (type == NET_ETHERTYPE_IPV4) handle_ipv4(frame, length);
}

void net_poll(void) {
    size_t length;
    while (virtio_net_recv(g_frame, sizeof(g_frame), &length) == 1)
        net_process(g_frame, length);
}

/* -------------------------------------------------------------------- DHCP */

static uint8_t g_bootp[600];

static size_t dhcp_build(uint8_t type, uint32_t xid, uint32_t requested,
                         uint32_t server) {
    uint8_t* bootp = g_bootp;
    memset(bootp, 0, 548);
    bootp[0] = 1;      /* request */
    bootp[1] = 1;      /* Ethernet */
    bootp[2] = 6;      /* MAC length */
    write_be32(bootp + 4, xid);
    write_be16(bootp + 10, 0x8000); /* broadcast */
    memcpy(bootp + 28, g_config.mac, 6);
    write_be32(bootp + 236, DHCP_MAGIC);
    size_t position = 240;
    bootp[position++] = 53;
    bootp[position++] = 1;
    bootp[position++] = type;
    bootp[position++] = 55;
    bootp[position++] = 4;
    bootp[position++] = 1;
    bootp[position++] = 3;
    bootp[position++] = 6;
    bootp[position++] = 54;
    if (requested) {
        bootp[position++] = 50;
        bootp[position++] = 4;
        write_be32(bootp + position, requested);
        position += 4;
    }
    if (server) {
        bootp[position++] = 54;
        bootp[position++] = 4;
        write_be32(bootp + position, server);
        position += 4;
    }
    bootp[position++] = 255;
    return position;
}

/* DHCP is sent as a broadcast from 0.0.0.0: no ARP and no assigned address. */
static int dhcp_send_packet(size_t bootp_length) {
    if (bootp_length + 8 > sizeof(g_payload)) return -E2BIG;
    write_be16(g_payload + 0, DHCP_CLIENT_PORT);
    write_be16(g_payload + 2, DHCP_SERVER_PORT);
    write_be16(g_payload + 4, (uint16_t)(8 + bootp_length));
    write_be16(g_payload + 6, 0);
    memcpy(g_payload + 8, g_bootp, bootp_length);
    return ip_send_raw(0, 0xFFFFFFFFu, g_broadcast, NET_IPPROTO_UDP,
                       g_payload, 8 + bootp_length);
}

struct dhcp_reply {
    bool valid;
    uint8_t type;
    uint32_t offered;
    uint32_t mask;
    uint32_t gateway;
    uint32_t dns;
    uint32_t server;
};

static bool dhcp_handle(const uint8_t* frame, size_t length, uint32_t xid,
                        struct dhcp_reply* reply) {
    uint8_t protocol;
    uint32_t source, destination;
    const uint8_t* payload;
    size_t payload_length;
    if (net_parse_ipv4(frame, length, &protocol, &source, &destination,
                       &payload, &payload_length) < 0)
        return false;
    if (protocol != NET_IPPROTO_UDP || payload_length < 8 + 240) return false;
    if (read_be16(payload + 2) != DHCP_CLIENT_PORT) return false;
    const uint8_t* bootp = payload + 8;
    if (bootp[0] != 2 || read_be32(bootp + 4) != xid) return false;
    if (read_be32(bootp + 236) != DHCP_MAGIC) return false;
    memset(reply, 0, sizeof(*reply));
    reply->offered = read_be32(bootp + 16);
    if (net_parse_dhcp_options(bootp + 240, payload_length - 8 - 240,
                               &reply->type, &reply->mask, &reply->gateway,
                               &reply->dns, &reply->server, NULL) < 0)
        return false;
    reply->valid = true;
    return true;
}

static bool dhcp_wait(uint32_t xid, uint8_t wanted, struct dhcp_reply* out) {
    for (int attempt = 0; attempt < 100; attempt++) {
        size_t length;
        if (virtio_net_recv(g_frame, sizeof(g_frame), &length) == 1) {
            struct dhcp_reply reply;
            if (dhcp_handle(g_frame, length, xid, &reply) &&
                reply.valid && reply.type == wanted) {
                *out = reply;
                return true;
            }
            net_process(g_frame, length);
        } else {
            hal_timer_sleep(10);
        }
    }
    return false;
}

static int dhcp_client_run(void) {
    uint32_t xid = 0x54414348u ^ (uint32_t)hal_timer_get_ticks();
    struct dhcp_reply offer;
    size_t length = dhcp_build(1, xid, 0, 0);
    if (dhcp_send_packet(length) < 0)
        return -EIO;
    if (!dhcp_wait(xid, 2, &offer)) return -ETIMEOUT;

    length = dhcp_build(3, xid, offer.offered, offer.server);
    if (dhcp_send_packet(length) < 0)
        return -EIO;
    struct dhcp_reply ack;
    if (!dhcp_wait(xid, 5, &ack)) return -ETIMEOUT;

    g_config.address = ack.offered;
    g_config.mask = ack.mask ? ack.mask : 0xFFFFFF00u;
    g_config.gateway = ack.gateway;
    g_config.dns = ack.dns;
    g_config.configured = true;
    return 0;
}

int net_init(void) {
    memset(&g_config, 0, sizeof(g_config));
    memset(g_arp, 0, sizeof(g_arp));
    memset(g_sockets, 0, sizeof(g_sockets));
    const uint8_t* mac = virtio_net_mac();
    bool mac_present = false;
    for (int i = 0; i < 6; i++) if (mac[i]) mac_present = true;
    if (!mac_present) return -ENODEV;
    memcpy(g_config.mac, mac, 6);
    int result = dhcp_client_run();
    char first[16], second[16], third[16];
    if (result == 0) {
        klog_info("net", "eth0: %s/%s gw %s",
                  net_format_ip(g_config.address, first, sizeof(first)),
                  net_format_ip(g_config.mask, second, sizeof(second)),
                  net_format_ip(g_config.gateway, third, sizeof(third)));
    } else {
        klog_warn("net", "DHCP failed (%d); interface has no address", result);
    }
    return result;
}
