/* tach - pure network parsers (host-testable) */
#ifndef _NET_NET_PARSE_H
#define _NET_NET_PARSE_H

#include <kernel/types.h>

#define NET_ETHERTYPE_IPV4 0x0800
#define NET_ETHERTYPE_ARP  0x0806
#define NET_ETH_HEADER_SIZE 14

#define NET_IPPROTO_ICMP 1
#define NET_IPPROTO_TCP  6
#define NET_IPPROTO_UDP  17

/* TCP flags. */
#define NET_TCP_FIN 0x01
#define NET_TCP_SYN 0x02
#define NET_TCP_RST 0x04
#define NET_TCP_PSH 0x08
#define NET_TCP_ACK 0x10

/* TCP connection states (subset used by the synchronous client). */
#define NET_TCP_CLOSED      0
#define NET_TCP_SYN_SENT    1
#define NET_TCP_ESTABLISHED 2
#define NET_TCP_FIN_WAIT_1  3
#define NET_TCP_FIN_WAIT_2  4
#define NET_TCP_CLOSE_WAIT  5
#define NET_TCP_LAST_ACK    6
#define NET_TCP_TIME_WAIT   7

/* Events fed to the state machine. */
#define NET_TCP_EVENT_ACTIVE_OPEN 1
#define NET_TCP_EVENT_SYN_ACK     2
#define NET_TCP_EVENT_ACK         3
#define NET_TCP_EVENT_FIN         4
#define NET_TCP_EVENT_CLOSE       5
#define NET_TCP_EVENT_TIMEOUT     6
#define NET_TCP_EVENT_RESET       7

/* Pure state transition, used by the stack and by the host tests. */
uint8_t net_tcp_next_state(uint8_t state, uint8_t event);
/* TCP checksum including the IPv4 pseudo-header (segment checksum field
 * must be zero when calling; 0 means the segment verifies). */
uint16_t net_tcp_checksum(uint32_t source, uint32_t destination,
                         const uint8_t* segment, size_t length);

uint16_t net_htons(uint16_t value);
uint32_t net_htonl(uint32_t value);
uint16_t net_checksum(const void* data, size_t length);

/* Ethernet + ARP. Returns 0 and fills the fields on a valid ARP frame. */
int net_parse_arp(const uint8_t* frame, size_t length, uint16_t* operation,
                  uint32_t* sender_ip, const uint8_t** sender_mac,
                  uint32_t* target_ip);

/* Ethernet + IPv4. Validates version/IHL/total length. */
int net_parse_ipv4(const uint8_t* frame, size_t length, uint8_t* protocol,
                   uint32_t* source, uint32_t* destination,
                   const uint8_t** payload, size_t* payload_length);

/* DHCP options (after the 240-byte BOOTP header). Fills the requested
 * fields when present; message_type is the DHCP message type (1 discover,
 * 2 offer, 3 request, 5 ack...). Returns 0 on success, -EINVAL if malformed. */
int net_parse_dhcp_options(const uint8_t* options, size_t length,
                          uint8_t* message_type, uint32_t* subnet_mask,
                          uint32_t* gateway, uint32_t* dns,
                          uint32_t* server_id, uint32_t* requested_ip);

#endif /* _NET_NET_PARSE_H */
