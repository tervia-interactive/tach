/* tach - pure network parsers */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <net/net_parse.h>

#define ARP_HEADER_SIZE 28
#define IPV4_MIN_HEADER 20
#define DHCP_OPTIONS_OFFSET 240

uint16_t net_htons(uint16_t value) {
    return (uint16_t)((value >> 8) | (value << 8));
}

uint32_t net_htonl(uint32_t value) {
    return ((value & 0x000000FFu) << 24) | ((value & 0x0000FF00u) << 8) |
           ((value & 0x00FF0000u) >> 8) | ((value & 0xFF000000u) >> 24);
}

uint16_t net_checksum(const void* data, size_t length) {
    const uint8_t* bytes = (const uint8_t*)data;
    uint32_t sum = 0;
    while (length > 1) {
        sum += (uint16_t)((bytes[0] << 8) | bytes[1]);
        bytes += 2;
        length -= 2;
    }
    if (length) sum += (uint16_t)(bytes[0] << 8);
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint16_t read_be16(const uint8_t* data) {
    return (uint16_t)((data[0] << 8) | data[1]);
}

static uint32_t read_be32(const uint8_t* data) {
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

int net_parse_arp(const uint8_t* frame, size_t length, uint16_t* operation,
                  uint32_t* sender_ip, const uint8_t** sender_mac,
                  uint32_t* target_ip) {
    if (!frame || length < NET_ETH_HEADER_SIZE + ARP_HEADER_SIZE)
        return -EINVAL;
    if (read_be16(frame + 12) != NET_ETHERTYPE_ARP) return -EINVAL;
    const uint8_t* arp = frame + NET_ETH_HEADER_SIZE;
    if (read_be16(arp) != 1 || read_be16(arp + 2) != NET_ETHERTYPE_IPV4)
        return -EINVAL;
    if (arp[4] != 6 || arp[5] != 4) return -EINVAL;
    if (operation) *operation = read_be16(arp + 6);
    if (sender_mac) *sender_mac = arp + 8;
    if (sender_ip) *sender_ip = read_be32(arp + 14);
    if (target_ip) *target_ip = read_be32(arp + 24);
    return 0;
}

int net_parse_ipv4(const uint8_t* frame, size_t length, uint8_t* protocol,
                   uint32_t* source, uint32_t* destination,
                   const uint8_t** payload, size_t* payload_length) {
    if (!frame || length < NET_ETH_HEADER_SIZE + IPV4_MIN_HEADER)
        return -EINVAL;
    if (read_be16(frame + 12) != NET_ETHERTYPE_IPV4) return -EINVAL;
    const uint8_t* ip = frame + NET_ETH_HEADER_SIZE;
    size_t available = length - NET_ETH_HEADER_SIZE;
    if ((ip[0] >> 4) != 4) return -EINVAL;
    size_t header_length = (size_t)(ip[0] & 0x0Fu) * 4;
    if (header_length < IPV4_MIN_HEADER || header_length > available)
        return -EINVAL;
    size_t total_length = read_be16(ip + 2);
    if (total_length < header_length || total_length > available)
        return -EINVAL;
    if (protocol) *protocol = ip[9];
    if (source) *source = read_be32(ip + 12);
    if (destination) *destination = read_be32(ip + 16);
    if (payload) *payload = ip + header_length;
    if (payload_length) *payload_length = total_length - header_length;
    return 0;
}

uint8_t net_tcp_next_state(uint8_t state, uint8_t event) {
    switch (state) {
        case NET_TCP_CLOSED:
            return event == NET_TCP_EVENT_ACTIVE_OPEN ? NET_TCP_SYN_SENT
                                                       : state;
        case NET_TCP_SYN_SENT:
            if (event == NET_TCP_EVENT_SYN_ACK) return NET_TCP_ESTABLISHED;
            if (event == NET_TCP_EVENT_RESET) return NET_TCP_CLOSED;
            return state;
        case NET_TCP_ESTABLISHED:
            if (event == NET_TCP_EVENT_FIN) return NET_TCP_CLOSE_WAIT;
            if (event == NET_TCP_EVENT_CLOSE) return NET_TCP_FIN_WAIT_1;
            return state;
        case NET_TCP_FIN_WAIT_1:
            if (event == NET_TCP_EVENT_ACK) return NET_TCP_FIN_WAIT_2;
            if (event == NET_TCP_EVENT_FIN) return NET_TCP_TIME_WAIT;
            return state;
        case NET_TCP_FIN_WAIT_2:
            return event == NET_TCP_EVENT_FIN ? NET_TCP_TIME_WAIT : state;
        case NET_TCP_CLOSE_WAIT:
            return event == NET_TCP_EVENT_CLOSE ? NET_TCP_LAST_ACK : state;
        case NET_TCP_LAST_ACK:
            return event == NET_TCP_EVENT_ACK ? NET_TCP_CLOSED : state;
        case NET_TCP_TIME_WAIT:
            return event == NET_TCP_EVENT_TIMEOUT ? NET_TCP_CLOSED : state;
        default:
            return state;
    }
}

uint16_t net_tcp_checksum(uint32_t source, uint32_t destination,
                         const uint8_t* segment, size_t length) {
    uint32_t sum = (source >> 16) + (source & 0xFFFFu) +
                   (destination >> 16) + (destination & 0xFFFFu) +
                   NET_IPPROTO_TCP + (uint32_t)length;
    const uint8_t* bytes = segment;
    size_t remaining = length;
    while (remaining > 1) {
        sum += (uint16_t)((bytes[0] << 8) | bytes[1]);
        bytes += 2;
        remaining -= 2;
    }
    if (remaining) sum += (uint16_t)(bytes[0] << 8);
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)~sum;
}

int net_parse_dhcp_options(const uint8_t* options, size_t length,
                           uint8_t* message_type, uint32_t* subnet_mask,
                           uint32_t* gateway, uint32_t* dns,
                           uint32_t* server_id, uint32_t* requested_ip) {
    if (!options) return -EINVAL;
    size_t cursor = 0;
    while (cursor < length) {
        uint8_t option = options[cursor++];
        if (option == 0) continue;       /* pad */
        if (option == 255) return 0;     /* end */
        if (cursor >= length) return -EINVAL;
        uint8_t size = options[cursor++];
        if (cursor + size > length) return -EINVAL;
        const uint8_t* value = options + cursor;
        switch (option) {
            case 53:
                if (message_type && size >= 1) *message_type = value[0];
                break;
            case 1:
                if (subnet_mask && size >= 4) *subnet_mask = read_be32(value);
                break;
            case 3:
                if (gateway && size >= 4) *gateway = read_be32(value);
                break;
            case 6:
                if (dns && size >= 4) *dns = read_be32(value);
                break;
            case 54:
                if (server_id && size >= 4) *server_id = read_be32(value);
                break;
            case 50:
                if (requested_ip && size >= 4) *requested_ip = read_be32(value);
                break;
            default:
                break;
        }
        cursor += size;
    }
    (void)DHCP_OPTIONS_OFFSET;
    return 0;
}
