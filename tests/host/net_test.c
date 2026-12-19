/*
 * tests/host/net_test.c
 * Host tests for the pure network parsers: checksum, ARP, IPv4 and DHCP.
 */
#include <kernel/string.h>
#include <net/net_parse.h>

#define CHECK(expression) do { if (!(expression)) return __LINE__; } while (0)

static void put_be16(uint8_t* data, uint16_t value) {
    data[0] = (uint8_t)(value >> 8);
    data[1] = (uint8_t)value;
}

static void put_be32(uint8_t* data, uint32_t value) {
    data[0] = (uint8_t)(value >> 24);
    data[1] = (uint8_t)(value >> 16);
    data[2] = (uint8_t)(value >> 8);
    data[3] = (uint8_t)value;
}

int main(void) {
    /* Byte order helpers. */
    CHECK(net_htons(0x1234) == 0x3412);
    CHECK(net_htonl(0x12345678) == 0x78563412);

    /* A header with its own checksum has a zero checksum over the whole. */
    uint8_t header[20];
    memset(header, 0, sizeof(header));
    header[0] = 0x45;
    put_be16(header + 2, 40);
    header[8] = 64;
    header[9] = 17;
    put_be32(header + 12, 0x0A00020F);
    put_be32(header + 16, 0x0A000202);
    uint16_t checksum = net_checksum(header, sizeof(header));
    put_be16(header + 10, checksum);
    CHECK(net_checksum(header, sizeof(header)) == 0);

    /* ARP request. */
    uint8_t frame[42];
    memset(frame, 0, sizeof(frame));
    put_be16(frame + 12, NET_ETHERTYPE_ARP);
    uint8_t* arp = frame + 14;
    put_be16(arp + 0, 1);
    put_be16(arp + 2, NET_ETHERTYPE_IPV4);
    arp[4] = 6;
    arp[5] = 4;
    put_be16(arp + 6, 1);
    const uint8_t sender_mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    memcpy(arp + 8, sender_mac, 6);
    put_be32(arp + 14, 0x0A00020F);
    put_be32(arp + 24, 0x0A000202);
    uint16_t operation = 0;
    uint32_t sender_ip = 0, target_ip = 0;
    const uint8_t* parsed_mac = 0;
    CHECK(net_parse_arp(frame, sizeof(frame), &operation, &sender_ip,
                        &parsed_mac, &target_ip) == 0);
    CHECK(operation == 1);
    CHECK(sender_ip == 0x0A00020F);
    CHECK(target_ip == 0x0A000202);
    CHECK(memcmp(parsed_mac, sender_mac, 6) == 0);
    CHECK(net_parse_arp(frame, 20, &operation, &sender_ip, &parsed_mac,
                        &target_ip) < 0);

    /* IPv4/UDP frame with a 2-byte payload. */
    uint8_t ip_frame[14 + 20 + 2];
    memset(ip_frame, 0, sizeof(ip_frame));
    put_be16(ip_frame + 12, NET_ETHERTYPE_IPV4);
    uint8_t* ip = ip_frame + 14;
    ip[0] = 0x45;
    put_be16(ip + 2, 22);
    ip[8] = 64;
    ip[9] = NET_IPPROTO_UDP;
    put_be32(ip + 12, 0x0A00020F);
    put_be32(ip + 16, 0x0A000202);
    memcpy(ip + 20, "hi", 2);
    uint8_t protocol = 0;
    uint32_t source = 0, destination = 0;
    const uint8_t* payload = 0;
    size_t payload_length = 0;
    CHECK(net_parse_ipv4(ip_frame, sizeof(ip_frame), &protocol, &source,
                         &destination, &payload, &payload_length) == 0);
    CHECK(protocol == NET_IPPROTO_UDP);
    CHECK(source == 0x0A00020F && destination == 0x0A000202);
    CHECK(payload_length == 2 && payload[0] == 'h' && payload[1] == 'i');
    put_be16(ip + 2, 100); /* total length beyond the frame */
    CHECK(net_parse_ipv4(ip_frame, sizeof(ip_frame), &protocol, &source,
                         &destination, &payload, &payload_length) < 0);

    /* DHCP options. */
    const uint8_t options[] = {
        53, 1, 5,
        1, 4, 255, 255, 255, 0,
        3, 4, 10, 0, 2, 2,
        6, 4, 8, 8, 8, 8,
        54, 4, 10, 0, 2, 2,
        255,
    };
    uint8_t message_type = 0;
    uint32_t mask = 0, gateway = 0, dns = 0, server = 0;
    CHECK(net_parse_dhcp_options(options, sizeof(options), &message_type,
                                 &mask, &gateway, &dns, &server, NULL) == 0);
    CHECK(message_type == 5);
    CHECK(mask == 0xFFFFFF00u);
    CHECK(gateway == 0x0A000202u);
    CHECK(dns == 0x08080808u);
    CHECK(server == 0x0A000202u);
    CHECK(net_parse_dhcp_options(options, 4, &message_type, &mask, &gateway,
                                 &dns, &server, NULL) < 0);

    /* TCP state machine. */
    CHECK(net_tcp_next_state(NET_TCP_CLOSED, NET_TCP_EVENT_ACTIVE_OPEN) ==
          NET_TCP_SYN_SENT);
    CHECK(net_tcp_next_state(NET_TCP_SYN_SENT, NET_TCP_EVENT_SYN_ACK) ==
          NET_TCP_ESTABLISHED);
    CHECK(net_tcp_next_state(NET_TCP_SYN_SENT, NET_TCP_EVENT_RESET) ==
          NET_TCP_CLOSED);
    CHECK(net_tcp_next_state(NET_TCP_ESTABLISHED, NET_TCP_EVENT_FIN) ==
          NET_TCP_CLOSE_WAIT);
    CHECK(net_tcp_next_state(NET_TCP_ESTABLISHED, NET_TCP_EVENT_CLOSE) ==
          NET_TCP_FIN_WAIT_1);
    CHECK(net_tcp_next_state(NET_TCP_FIN_WAIT_1, NET_TCP_EVENT_ACK) ==
          NET_TCP_FIN_WAIT_2);
    CHECK(net_tcp_next_state(NET_TCP_FIN_WAIT_1, NET_TCP_EVENT_FIN) ==
          NET_TCP_TIME_WAIT);
    CHECK(net_tcp_next_state(NET_TCP_FIN_WAIT_2, NET_TCP_EVENT_FIN) ==
          NET_TCP_TIME_WAIT);
    CHECK(net_tcp_next_state(NET_TCP_CLOSE_WAIT, NET_TCP_EVENT_CLOSE) ==
          NET_TCP_LAST_ACK);
    CHECK(net_tcp_next_state(NET_TCP_LAST_ACK, NET_TCP_EVENT_ACK) ==
          NET_TCP_CLOSED);
    CHECK(net_tcp_next_state(NET_TCP_TIME_WAIT, NET_TCP_EVENT_TIMEOUT) ==
          NET_TCP_CLOSED);
    CHECK(net_tcp_next_state(NET_TCP_ESTABLISHED, NET_TCP_EVENT_SYN_ACK) ==
          NET_TCP_ESTABLISHED);

    /* TCP checksum with pseudo-header: a segment carrying its own checksum
     * must sum to zero. */
    uint8_t segment[20];
    memset(segment, 0, sizeof(segment));
    put_be16(segment + 0, 40000);
    put_be16(segment + 2, 80);
    put_be32(segment + 4, 0x11223344);
    put_be32(segment + 8, 0x55667788);
    segment[12] = 5 << 4;
    segment[13] = NET_TCP_ACK;
    put_be16(segment + 14, 4096);
    uint16_t tcp_sum = net_tcp_checksum(0x0A00020F, 0x0A000202,
                                       segment, sizeof(segment));
    put_be16(segment + 16, tcp_sum);
    CHECK(net_tcp_checksum(0x0A00020F, 0x0A000202, segment,
                           sizeof(segment)) == 0);
    return 0;
}
