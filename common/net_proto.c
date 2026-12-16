#include "net_proto.h"
#include "string.h"

uint16_t net_checksum(const void *data, uint32_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t sum = 0;

    while (len > 1U) {
        uint16_t word = ((uint16_t)p[0] << 8) | (uint16_t)p[1];
        sum += word;
        p += 2;
        len -= 2;
    }
    if (len == 1U) {
        sum += ((uint16_t)p[0] << 8);
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFU) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xFFFFU);
}

uint32_t net_build_arp_request(uint8_t *buf, const uint8_t src_mac[6],
                               uint32_t src_ip, uint32_t dst_ip) {
    eth_hdr_t *eth = (eth_hdr_t *)buf;
    arp_pkt_t *arp = (arp_pkt_t *)(buf + sizeof(eth_hdr_t));

    memset(eth->dst_mac, 0xFF, 6);
    memcpy(eth->src_mac, src_mac, 6);
    eth->ethertype = htons(ETH_TYPE_ARP);

    arp->htype = htons(1U);
    arp->ptype = htons(ETH_TYPE_IPV4);
    arp->hlen  = 6U;
    arp->plen  = 4U;
    arp->oper  = htons(ARP_OP_REQUEST);
    memcpy(arp->sha, src_mac, 6);
    arp->spa   = htonl(src_ip);
    memset(arp->tha, 0x00, 6);
    arp->tpa   = htonl(dst_ip);

    uint32_t total = sizeof(eth_hdr_t) + sizeof(arp_pkt_t);
    if (total < 60U) {
        memset(buf + total, 0, 60U - total);
        total = 60U;
    }
    return total;
}

uint32_t net_build_arp_reply(uint8_t *buf, const uint8_t src_mac[6], uint32_t src_ip,
                             const uint8_t dst_mac[6], uint32_t dst_ip) {
    eth_hdr_t *eth = (eth_hdr_t *)buf;
    arp_pkt_t *arp = (arp_pkt_t *)(buf + sizeof(eth_hdr_t));

    memcpy(eth->dst_mac, dst_mac, 6);
    memcpy(eth->src_mac, src_mac, 6);
    eth->ethertype = htons(ETH_TYPE_ARP);

    arp->htype = htons(1U);
    arp->ptype = htons(ETH_TYPE_IPV4);
    arp->hlen  = 6U;
    arp->plen  = 4U;
    arp->oper  = htons(ARP_OP_REPLY);
    memcpy(arp->sha, src_mac, 6);
    arp->spa   = htonl(src_ip);
    memcpy(arp->tha, dst_mac, 6);
    arp->tpa   = htonl(dst_ip);

    uint32_t total = sizeof(eth_hdr_t) + sizeof(arp_pkt_t);
    if (total < 60U) {
        memset(buf + total, 0, 60U - total);
        total = 60U;
    }
    return total;
}

uint32_t net_build_icmp_echo(uint8_t *buf,
                             const uint8_t src_mac[6], const uint8_t dst_mac[6],
                             uint32_t src_ip, uint32_t dst_ip,
                             uint8_t type, uint16_t id, uint16_t seq,
                             const void *payload, uint16_t payload_len) {
    if (payload_len > 1400U) {
        payload_len = 1400U;
    }
    eth_hdr_t  *eth  = (eth_hdr_t *)buf;
    ipv4_hdr_t *ip   = (ipv4_hdr_t *)(buf + sizeof(eth_hdr_t));
    icmp_hdr_t *icmp = (icmp_hdr_t *)(buf + sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t));
    uint8_t    *data = buf + sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t) + sizeof(icmp_hdr_t);

    memcpy(eth->dst_mac, dst_mac, 6);
    memcpy(eth->src_mac, src_mac, 6);
    eth->ethertype = htons(ETH_TYPE_IPV4);

    uint16_t ip_total = (uint16_t)(sizeof(ipv4_hdr_t) + sizeof(icmp_hdr_t) + payload_len);
    ip->ver_ihl   = 0x45U;
    ip->tos       = 0x00U;
    ip->total_len = htons(ip_total);
    ip->id        = htons(seq);
    ip->frag_off  = htons(0x4000U); /* DF */
    ip->ttl       = 64U;
    ip->proto     = IP_PROTO_ICMP;
    ip->checksum  = 0U;
    ip->src_ip    = htonl(src_ip);
    ip->dst_ip    = htonl(dst_ip);
    ip->checksum  = htons(net_checksum(ip, sizeof(ipv4_hdr_t)));

    icmp->type     = type;
    icmp->code     = 0U;
    icmp->checksum = 0U;
    icmp->id       = htons(id);
    icmp->seq      = htons(seq);
    if (payload && payload_len > 0U) {
        memcpy(data, payload, payload_len);
    }
    uint32_t icmp_len = sizeof(icmp_hdr_t) + payload_len;
    icmp->checksum = htons(net_checksum(icmp, icmp_len));

    uint32_t total = sizeof(eth_hdr_t) + ip_total;
    if (total < 60U) {
        memset(buf + total, 0, 60U - total);
        total = 60U;
    }
    return total;
}

bool net_parse_arp(const uint8_t *frame, uint32_t len, parsed_arp_t *out) {
    if (len < sizeof(eth_hdr_t) + sizeof(arp_pkt_t)) {
        return false;
    }
    const eth_hdr_t *eth = (const eth_hdr_t *)frame;
    if (ntohs(eth->ethertype) != ETH_TYPE_ARP) {
        return false;
    }
    const arp_pkt_t *arp = (const arp_pkt_t *)(frame + sizeof(eth_hdr_t));
    if (ntohs(arp->htype) != 1U || ntohs(arp->ptype) != ETH_TYPE_IPV4 ||
        arp->hlen != 6U || arp->plen != 4U) {
        return false;
    }
    out->oper = ntohs(arp->oper);
    memcpy(out->sha, arp->sha, 6);
    out->spa = ntohl(arp->spa);
    memcpy(out->tha, arp->tha, 6);
    out->tpa = ntohl(arp->tpa);
    return true;
}

bool net_parse_icmp(const uint8_t *frame, uint32_t len, uint32_t expected_dst_ip, parsed_icmp_t *out) {
    if (len < sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t) + sizeof(icmp_hdr_t)) {
        return false;
    }
    const eth_hdr_t *eth = (const eth_hdr_t *)frame;
    if (ntohs(eth->ethertype) != ETH_TYPE_IPV4) {
        return false;
    }
    const ipv4_hdr_t *ip = (const ipv4_hdr_t *)(frame + sizeof(eth_hdr_t));
    uint8_t ver = (uint8_t)(ip->ver_ihl >> 4);
    uint8_t ihl = (uint8_t)((ip->ver_ihl & 0x0FU) * 4U);
    if (ver != 4U || ihl < 20U || ip->proto != IP_PROTO_ICMP) {
        return false;
    }
    uint16_t ip_total = ntohs(ip->total_len);
    if (ip_total < (uint16_t)(ihl + sizeof(icmp_hdr_t))) {
        return false;
    }
    if (sizeof(eth_hdr_t) + ip_total > len) {
        return false;
    }
    uint32_t dst_ip = ntohl(ip->dst_ip);
    if (expected_dst_ip != 0U && dst_ip != expected_dst_ip) {
        return false;
    }

    const icmp_hdr_t *icmp = (const icmp_hdr_t *)(frame + sizeof(eth_hdr_t) + ihl);
    uint32_t icmp_len = (uint32_t)ip_total - (uint32_t)ihl;
    if (net_checksum(icmp, icmp_len) != 0U) {
        return false;
    }

    memcpy(out->src_mac, eth->src_mac, 6);
    out->src_ip = ntohl(ip->src_ip);
    out->dst_ip = dst_ip;
    out->type = icmp->type;
    out->code = icmp->code;
    out->id = ntohs(icmp->id);
    out->seq = ntohs(icmp->seq);
    out->payload = (const uint8_t *)icmp + sizeof(icmp_hdr_t);
    out->payload_len = (uint16_t)(icmp_len - sizeof(icmp_hdr_t));
    return true;
}
