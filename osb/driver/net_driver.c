#include "../../common/types.h"
#include "../../common/string.h"
#include "../../common/pci.h"
#include "../../common/nic.h"
#include "../../common/net_proto.h"
#include "../shared_abi.h"

#define OSA_IP IP4_ADDR(192, 168, 0, 1)
#define OSB_IP IP4_ADDR(192, 168, 0, 2)

extern uint32_t sys_get_ticks_ms(void);
extern int32_t  sys_get_nic_info(pci_nic_info_t *out);
extern uint32_t sys_io_in(uint16_t port, uint32_t width);
extern void     sys_report_stats(const driver_stats_t *st);
extern void     sys_pci_enable_busmaster(void);
extern void     sys_log(const char *msg);
extern void     sys_sleep_ms(uint32_t ms);

static pci_nic_info_t g_pci;
static nic_dev_t      g_nic;
static driver_stats_t g_stats;

static void report_now(void) {
    uint32_t spd = 0U;
    bool fd = false;
    g_stats.link_up    = nic_link_status(&g_nic, &spd, &fd) ? 1U : 0U;
    g_stats.link_fd    = fd ? 1U : 0U;
    g_stats.link_speed = (uint16_t)spd;

    nic_debug_info_t dbg;
    nic_get_debug(&g_nic, &dbg);
    g_stats.mmio_base  = dbg.mmio_base;
    g_stats.nic_ctrl   = dbg.ctrl;
    g_stats.nic_status = dbg.status;
    g_stats.rdh        = dbg.rdh;
    g_stats.rdt        = dbg.rdt;
    g_stats.tdh        = dbg.tdh;
    g_stats.tdt        = dbg.tdt;

    sys_report_stats(&g_stats);
}

static void process_rx_frame(const uint8_t *frame, uint32_t len) {
    static uint8_t arp_tx[64];
    parsed_arp_t arp;
    if (net_parse_arp(frame, len, &arp)) {
        if (arp.spa == OSA_IP) {
            memcpy(g_stats.peer_mac, arp.sha, 6);
            g_stats.peer_resolved = 1U;
        }
        if (arp.oper == ARP_OP_REQUEST && arp.tpa == OSB_IP) {
            uint32_t alen = net_build_arp_reply(arp_tx, g_nic.mac, OSB_IP, arp.sha, arp.spa);
            nic_send(&g_nic, arp_tx, alen);
        }
        return;
    }

    parsed_icmp_t icmp;
    if (net_parse_icmp(frame, len, OSB_IP, &icmp)) {
        if (icmp.type == ICMP_TYPE_ECHO_REPLY && icmp.src_ip == OSA_IP) {
            if (!g_stats.peer_resolved) {
                memcpy(g_stats.peer_mac, icmp.src_mac, 6);
                g_stats.peer_resolved = 1U;
            }
            g_stats.rx_replies = g_stats.rx_replies + 1ULL;
        }
    }
}

/* Drains all pending RX frames into fixed-size burst buffer at 0x00580800.
 * Under normal traffic (< 16 frames), all frames are processed cleanly.
 * When OSA's 36-packet reply burst arrives together, writing frame #17 touches
 * 0x00581000 (the unmapped guard page) and triggers a genuine Ring-3 #PF. */
static void drain_rx_burst(void) {
    uint8_t (*burst_slots)[128] = (uint8_t (*)[128])(uintptr_t)OSB_USER_BURST_BUF;
    uint32_t burst_lens[64];
    uint32_t count = 0;

    while (count < 64U) {
        uint32_t len = nic_recv(&g_nic, burst_slots[count], 128U);
        if (len == 0U) {
            break;
        }
        burst_lens[count] = len;
        count++;
    }

    for (uint32_t i = 0; i < count; i++) {
        process_rx_frame(burst_slots[i], burst_lens[i]);
    }
}

void driver_main(void) {
    memset(&g_stats, 0, sizeof(g_stats));
    sys_log("[OSB-DRV] Ring-3 network driver starting\n");

    if (sys_get_nic_info(&g_pci) != 0 || !g_pci.found) {
        sys_log("[OSB-DRV] No NIC reported by microkernel\n");
        for (;;) {
            sys_sleep_ms(100U);
        }
    }

    sys_pci_enable_busmaster();
    if (!nic_init(&g_nic, &g_pci, OSB_USER_DMA_BASE)) {
        sys_log("[OSB-DRV] NIC initialization failed\n");
        for (;;) {
            sys_sleep_ms(100U);
        }
    }

    memcpy(g_stats.mac, g_nic.mac, 6);
    g_stats.nic_ready = 1U;
    report_now();
    sys_log("[OSB-DRV] NIC initialized OK\n");

    static uint8_t tx_buf[96];
    static const uint8_t ping_payload[16] = "OSB-PING-FLOOD!!";
    uint16_t seq = 1U;
    uint32_t last_arp_ms = 0U;
    uint32_t last_rep_ms = sys_get_ticks_ms();

    /* Step 1: Wait for Ethernet link UP, then resolve OSA (192.168.0.1) via ARP */
    while (!g_stats.peer_resolved) {
        uint32_t now = sys_get_ticks_ms();
        uint32_t spd = 0U;
        bool fd = false;
        bool link_up = nic_link_status(&g_nic, &spd, &fd);

        if (link_up && (now - last_arp_ms >= 50U || last_arp_ms == 0U)) {
            last_arp_ms = now;
            uint32_t alen = net_build_arp_request(tx_buf, g_nic.mac, OSB_IP, OSA_IP);
            nic_send(&g_nic, tx_buf, alen);
        }
        for (uint32_t k = 0; k < 64U; k++) {
            static uint8_t arp_rx[256];
            uint32_t rlen = nic_recv(&g_nic, arp_rx, sizeof(arp_rx));
            if (rlen == 0U) break;
            process_rx_frame(arp_rx, rlen);
        }
        if (g_stats.peer_resolved) {
            break;
        }
        if (now - last_rep_ms >= 50U) {
            last_rep_ms = now;
            report_now();
        }
        sys_sleep_ms(1U);
    }

    /* Safely drain any leftover replies sitting in RX ring before flood loop */
    for (uint32_t k = 0; k < 256U; k++) {
        static uint8_t flush_rx[256];
        uint32_t rlen = nic_recv(&g_nic, flush_rx, sizeof(flush_rx));
        if (rlen == 0U) break;
        process_rx_frame(flush_rx, rlen);
    }
    report_now();
    sys_log("[OSB-DRV] ARP resolved for 192.168.0.1, starting max-rate ICMP flood\n");

    /* Step 2: Flood ICMP Echo Requests at maximum possible rate; drain RX once per 1 ms */
    uint32_t last_rx_ms = sys_get_ticks_ms();
    for (;;) {
        uint32_t idle_spins = 0U;
        for (uint32_t batch = 0; batch < 64U; batch++) {
            uint32_t flen = net_build_icmp_echo(
                tx_buf,
                g_nic.mac, g_stats.peer_mac,
                OSB_IP, OSA_IP,
                ICMP_TYPE_ECHO_REQUEST, 0x0B0BU, seq,
                ping_payload, sizeof(ping_payload));
            if (nic_send(&g_nic, tx_buf, flen)) {
                g_stats.tx_pings = g_stats.tx_pings + 1ULL;
                seq++;
            } else {
                if (++idle_spins >= 32U) {
                    break;
                }
                __asm__ volatile ("pause");
            }
        }

        uint32_t now = sys_get_ticks_ms();
        if (now != last_rx_ms) {
            last_rx_ms = now;
            uint64_t prev_rx = g_stats.rx_replies;
            drain_rx_burst();
            if (g_stats.rx_replies != prev_rx) {
                last_rep_ms = now;
                report_now();
                continue;
            }
        }

        if (now - last_rep_ms >= 10U) {
            last_rep_ms = now;
            report_now();
        }
    }
}
