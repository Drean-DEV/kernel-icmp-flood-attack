#ifndef COMMON_NET_PROTO_H
#define COMMON_NET_PROTO_H

#include "types.h"

#define ETH_TYPE_ARP  0x0806U
#define ETH_TYPE_IPV4 0x0800U

#define IP_PROTO_ICMP 1U

#define ARP_OP_REQUEST 1U
#define ARP_OP_REPLY   2U

#define ICMP_TYPE_ECHO_REPLY   0U
#define ICMP_TYPE_ECHO_REQUEST 8U

typedef struct PACKED {
    uint8_t  dst_mac[6];
    uint8_t  src_mac[6];
    uint16_t ethertype;
} eth_hdr_t;

typedef struct PACKED {
    uint16_t htype;
    uint16_t ptype;
    uint8_t  hlen;
    uint8_t  plen;
    uint16_t oper;
    uint8_t  sha[6];
    uint32_t spa;
    uint8_t  tha[6];
    uint32_t tpa;
} arp_pkt_t;

typedef struct PACKED {
    uint8_t  ver_ihl;
    uint8_t  tos;
    uint16_t total_len;
    uint16_t id;
    uint16_t frag_off;
    uint8_t  ttl;
    uint8_t  proto;
    uint16_t checksum;
    uint32_t src_ip;
    uint32_t dst_ip;
} ipv4_hdr_t;

typedef struct PACKED {
    uint8_t  type;
    uint8_t  code;
    uint16_t checksum;
    uint16_t id;
    uint16_t seq;
} icmp_hdr_t;

typedef struct {
    uint16_t oper;
    uint8_t  sha[6];
    uint32_t spa; /* host byte order */
    uint8_t  tha[6];
    uint32_t tpa; /* host byte order */
} parsed_arp_t;

typedef struct {
    uint8_t  src_mac[6];
    uint32_t src_ip;  /* host byte order */
    uint32_t dst_ip;  /* host byte order */
    uint8_t  type;
    uint8_t  code;
    uint16_t id;
    uint16_t seq;
    const uint8_t *payload;
    uint16_t payload_len;
} parsed_icmp_t;

uint16_t net_checksum(const void *data, uint32_t len);

uint32_t net_build_arp_request(uint8_t *buf, const uint8_t src_mac[6],
                               uint32_t src_ip, uint32_t dst_ip);

uint32_t net_build_arp_reply(uint8_t *buf, const uint8_t src_mac[6], uint32_t src_ip,
                             const uint8_t dst_mac[6], uint32_t dst_ip);

uint32_t net_build_icmp_echo(uint8_t *buf,
                             const uint8_t src_mac[6], const uint8_t dst_mac[6],
                             uint32_t src_ip, uint32_t dst_ip,
                             uint8_t type, uint16_t id, uint16_t seq,
                             const void *payload, uint16_t payload_len);

bool net_parse_arp(const uint8_t *frame, uint32_t len, parsed_arp_t *out);
bool net_parse_icmp(const uint8_t *frame, uint32_t len, uint32_t expected_dst_ip, parsed_icmp_t *out);

#endif /* COMMON_NET_PROTO_H */
