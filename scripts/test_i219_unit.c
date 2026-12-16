#include "../common/types.h"
#include "../common/pci.h"
#include "../common/nic.h"
#include "../common/net_proto.h"
#include "../common/string.h"

/* Freestanding 32-bit Linux int 0x80 helpers (no glibc-32bit headers required) */
static void sys_write_str(const char *s) {
    uint32_t len = (uint32_t)strlen(s);
    int32_t ret;
    __asm__ volatile (
        "int $0x80"
        : "=a"(ret)
        : "a"(4U), "b"(1U), "c"(s), "d"(len)
        : "memory"
    );
    (void)ret;
}

static void __attribute__((noreturn)) sys_exit(int code) {
    __asm__ volatile (
        "int $0x80"
        :
        : "a"(1U), "b"((uint32_t)code)
    );
    for (;;) {}
}

static void fail_at(const char *msg, int line) {
    char buf[192];
    snprintf(buf, sizeof(buf), "FAIL line %d: %s\n", line, msg);
    sys_write_str(buf);
    sys_exit(1);
}

#define CHECK(cond) do { if (!(cond)) fail_at(#cond, __LINE__); } while (0)

static uint8_t g_mmio[128 * 1024] __attribute__((aligned(4096)));
static uint8_t g_dma[1024 * 1024] __attribute__((aligned(4096)));

static uint32_t g_sleep_calls = 0;
static bool     g_saw_fextnvm11_before_rst = false;
static bool     g_saw_ctrl_rst = false;
static bool     g_saw_phy_rst_during_rst = false;
static uint32_t g_tx_drain_polls = 0;
static bool     g_simulate_tx_drain = false;

static inline uint32_t mmio_r32(uint32_t off) {
    return *(volatile uint32_t *)(g_mmio + off);
}

static inline void mmio_w32(uint32_t off, uint32_t val) {
    *(volatile uint32_t *)(g_mmio + off) = val;
}

/* Mock PCI + sleep symbols required by common/nic.c */
uint32_t pci_find_mmio_bar(const pci_nic_info_t *nic) {
    (void)nic;
    return (uint32_t)(uintptr_t)g_mmio;
}

bool pci_is_intel_i219(uint16_t vid, uint16_t did) {
    if (vid != 0x8086U) return false;
    return (did == 0x15D7U || did == 0x15D8U || did == 0x156FU);
}

void os_sleep_ms(uint32_t ms) {
    g_sleep_calls++;

    /* Phase 1: nic_sleep_ms(2) right after FEXTNVM11 + RCTL=0 before TX drain / reset */
    if (ms == 2U && !g_saw_ctrl_rst) {
        if ((mmio_r32(0x5BBCU) & 0x00002000U) != 0U) {
            g_saw_fextnvm11_before_rst = true;
        }
    }

    /* Phase 2: TX drain loop (TDH catching up to TDT) */
    if (g_simulate_tx_drain && ms == 1U && !g_saw_ctrl_rst) {
        g_tx_drain_polls++;
        if (g_tx_drain_polls >= 3U) {
            mmio_w32(0x3810U, mmio_r32(0x3818U)); /* TDH = TDT */
        }
    }

    /* Phase 3: nic_sleep_ms(20) immediately after writing CTRL.RST */
    if (ms == 20U) {
        uint32_t ctrl = mmio_r32(0x0000U);
        if (ctrl & (1U << 26)) {
            g_saw_ctrl_rst = true;
        }
        if (ctrl & (1U << 31)) {
            g_saw_phy_rst_during_rst = true;
        }
        /* Simulate hardware MAC reset clearing RST and volatile regs while preserving link */
        mmio_w32(0x0000U, 0x00000040U);     /* SLU */
        mmio_w32(0x0008U, 0x00080383U);     /* Link UP, 1000M, Full-Duplex */
        mmio_w32(0x5BBCU, 0x00000000U);     /* Reset clears FEXTNVM11 */
        mmio_w32(0x0F28U, 0x00000000U);     /* Reset clears IOSFPC */
        mmio_w32(0x3840U, 0x30000000U);     /* Default TARC0 with CB_MULTIQ_3_REQ */
        mmio_w32(0x0100U, 0x00000000U);
        mmio_w32(0x0400U, 0x00000000U);
    }
}

static void reset_mock_hw(bool preload_mac, bool pending_tx) {
    memset(g_mmio, 0, sizeof(g_mmio));
    memset(g_dma, 0, sizeof(g_dma));
    g_sleep_calls = 0;
    g_saw_fextnvm11_before_rst = false;
    g_saw_ctrl_rst = false;
    g_saw_phy_rst_during_rst = false;
    g_tx_drain_polls = 0;
    g_simulate_tx_drain = pending_tx;

    mmio_w32(0x0008U, 0x00080383U); /* STATUS: Link Up 1000M FD */
    mmio_w32(0x3840U, 0x30000000U); /* TARC0 default */
    if (preload_mac) {
        mmio_w32(0x5400U, 0x33221100U);
        mmio_w32(0x5404U, 0x80005544U);
    }
    if (pending_tx) {
        mmio_w32(0x0400U, (1U << 1)); /* TCTL.EN = 1 */
        mmio_w32(0x3808U, 64U * 16U); /* TDLEN != 0 */
        mmio_w32(0x3810U, 10U);       /* TDH = 10 */
        mmio_w32(0x3818U, 15U);       /* TDT = 15 */
    }
}

void _start(void) {
    pci_nic_info_t pci;
    memset(&pci, 0, sizeof(pci));
    pci.found = true;
    pci.vendor_id = 0x8086U;
    pci.device_id = 0x15D7U; /* Intel I219-LM */
    pci.nic_type = NIC_TYPE_E1000;

    nic_dev_t dev;

    /* 1. Fresh boot init with preloaded RAL0/RAH0 MAC */
    reset_mock_hw(true, false);
    CHECK(nic_init(&dev, &pci, (uintptr_t)g_dma));
    CHECK(g_saw_fextnvm11_before_rst);
    CHECK(g_saw_ctrl_rst);
    CHECK(!g_saw_phy_rst_during_rst);

    /* Verify MAC preserved */
    CHECK(dev.mac[0] == 0x00U && dev.mac[1] == 0x11U && dev.mac[2] == 0x22U);
    CHECK(dev.mac[3] == 0x33U && dev.mac[4] == 0x44U && dev.mac[5] == 0x55U);

    /* Verify I219-LM / PCH-SPT errata registers */
    CHECK((mmio_r32(0x5BBCU) & 0x00002000U) != 0U);      /* FEXTNVM11.DISABLE_MULR_FIX */
    CHECK((mmio_r32(0x0F28U) & 0x00010000U) != 0U);      /* IOSFPC.RDMTS_HEX */
    CHECK((mmio_r32(0x3840U) & 0x30000000U) == 0x20000000U); /* TARC0 CB_MULTIQ_2_REQ */
    CHECK((mmio_r32(0x0018U) & (1U << 28)) != 0U);       /* CTRL_EXT.DRV_LOAD */
    CHECK((mmio_r32(0x0000U) & (1U << 6)) != 0U);        /* CTRL.SLU */
    CHECK((mmio_r32(0x0000U) & ((1U << 3) | (1U << 7) | (1U << 11) | (1U << 12) |
                                (1U << 27) | (1U << 28) | (1U << 30) | (1U << 31))) == 0U);
    CHECK(mmio_r32(0x5008U) == 0U);                      /* RFCTL */
    CHECK(mmio_r32(0x5000U) == 0U);                      /* RXCSUM */
    CHECK(mmio_r32(0x2820U) == 0U);                      /* RDTR */
    CHECK(mmio_r32(0x282CU) == 0U);                      /* RADV */
    CHECK(mmio_r32(0x2828U) == ((1U << 25) | (1U << 24) | (1U << 16)));
    CHECK(mmio_r32(0x2928U) == mmio_r32(0x2828U));
    CHECK(mmio_r32(0x3828U) == ((1U << 25) | (1U << 24) | (1U << 22) | (1U << 16) | (1U << 8) | 0x1FU));
    CHECK(mmio_r32(0x3928U) == mmio_r32(0x3828U));
    CHECK(mmio_r32(0x2818U) == 127U);                    /* RDT */
    CHECK((mmio_r32(0x0100U) & (1U << 1)) != 0U);        /* RCTL.EN */
    CHECK((mmio_r32(0x0400U) & (1U << 1)) != 0U);        /* TCTL.EN */

    /* Verify link status reporting across speeds & down */
    uint32_t spd = 0;
    bool fd = false;
    CHECK(nic_link_status(&dev, &spd, &fd) && spd == 1000U && fd);
    mmio_w32(0x0008U, 0x00000043U); /* LU | FD | 100M */
    CHECK(nic_link_status(&dev, &spd, &fd) && spd == 100U && fd);
    mmio_w32(0x0008U, 0x00000000U); /* Link DOWN */
    CHECK(!nic_link_status(&dev, &spd, &fd));
    mmio_w32(0x0008U, 0x00080383U);

    /* Verify nic_get_debug */
    nic_debug_info_t dbg;
    nic_get_debug(&dev, &dbg);
    CHECK(dbg.mmio_base == (uint32_t)(uintptr_t)g_mmio);
    CHECK(dbg.rdt == 127U && dbg.tdh == 0U && dbg.tdt == 0U);

    /* 2. Simulated crash & re-init with pending TX descriptors (10 cycles) */
    for (int cycle = 0; cycle < 10; cycle++) {
        g_saw_fextnvm11_before_rst = false;
        g_saw_ctrl_rst = false;
        g_saw_phy_rst_during_rst = false;
        g_tx_drain_polls = 0;
        g_simulate_tx_drain = true;
        mmio_w32(0x3810U, 5U);
        mmio_w32(0x3818U, 12U);
        CHECK(nic_init(&dev, &pci, (uintptr_t)g_dma));
        CHECK(g_tx_drain_polls == 3U);
        CHECK(g_saw_fextnvm11_before_rst);
        CHECK(g_saw_ctrl_rst);
        CHECK(!g_saw_phy_rst_during_rst);
    }

    /* 3. Verify TX + RX + bad-descriptor recovery + ARP/ICMP checksums */
    uint8_t frame[128];
    const uint8_t dst_mac[6] = {0x02, 0x19, 0x00, 0x00, 0x00, 0x01};
    const uint8_t payload[16] = "I219-LM-TEST-OK!";
    uint32_t flen = net_build_icmp_echo(frame, dev.mac, dst_mac,
                                        IP4_ADDR(192,168,0,2), IP4_ADDR(192,168,0,1),
                                        ICMP_TYPE_ECHO_REQUEST, 0x1234U, 1U,
                                        payload, sizeof(payload));
    CHECK(flen == 60U);
    CHECK(nic_send(&dev, frame, flen));
    CHECK(mmio_r32(0x3818U) == 1U); /* TDT advanced */

    typedef struct PACKED {
        uint64_t addr;
        uint16_t length;
        uint16_t checksum;
        uint8_t  status;
        uint8_t  errors;
        uint16_t special;
    } rx_desc_t;
    rx_desc_t *rxd = (rx_desc_t *)g_dma;
    rxd[0].length = 60U;
    rxd[0].status = 3U;    /* DD | EOP */
    rxd[0].errors = 0x01U; /* CE error */

    uint8_t reply[128];
    uint32_t rlen = net_build_icmp_echo(reply, dst_mac, dev.mac,
                                        IP4_ADDR(192,168,0,1), IP4_ADDR(192,168,0,2),
                                        ICMP_TYPE_ECHO_REPLY, 0x1234U, 1U,
                                        payload, sizeof(payload));
    memcpy((void *)(g_dma + 0x1000U + 2048U), reply, rlen);
    rxd[1].length = (uint16_t)rlen;
    rxd[1].status = 3U; /* DD | EOP */
    rxd[1].errors = 0U;

    uint8_t rx_out[256];
    uint32_t got = nic_recv(&dev, rx_out, sizeof(rx_out));
    CHECK(got == rlen);
    CHECK(rxd[0].status == 0U && rxd[0].errors == 0U && rxd[0].length == 0U);
    CHECK(rxd[1].status == 0U);
    CHECK(dev.rx_cur == 2U);

    parsed_icmp_t parsed;
    CHECK(net_parse_icmp(rx_out, got, IP4_ADDR(192,168,0,2), &parsed));
    CHECK(parsed.type == ICMP_TYPE_ECHO_REPLY && parsed.id == 0x1234U && parsed.seq == 1U);
    CHECK(parsed.payload_len == sizeof(payload) && memcmp(parsed.payload, payload, sizeof(payload)) == 0);

    uint8_t arp_req[64];
    uint32_t alen = net_build_arp_request(arp_req, dev.mac, IP4_ADDR(192,168,0,2), IP4_ADDR(192,168,0,1));
    CHECK(alen == 60U);
    parsed_arp_t parp;
    CHECK(net_parse_arp(arp_req, alen, &parp));
    CHECK(parp.oper == ARP_OP_REQUEST && parp.spa == IP4_ADDR(192,168,0,2) && parp.tpa == IP4_ADDR(192,168,0,1));

    sys_write_str("ALL I219-LM (8086:15d7) UNIT TESTS PASSED!\n");
    sys_exit(0);
}
