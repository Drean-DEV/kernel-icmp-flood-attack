#include "nic.h"
#include "string.h"

#ifdef NIC_RING3_SYSCALL
extern uint32_t sys_io_in(uint16_t port, uint32_t width);
extern void     sys_io_out(uint16_t port, uint32_t width, uint32_t val);
extern void     sys_sleep_ms(uint32_t ms);

static inline uint8_t  nic_inb(uint16_t p)              { return (uint8_t)sys_io_in(p, 1); }
static inline uint16_t nic_inw(uint16_t p)              { return (uint16_t)sys_io_in(p, 2); }
static inline uint32_t nic_inl(uint16_t p)              { return sys_io_in(p, 4); }
static inline void     nic_outb(uint16_t p, uint8_t v)  { sys_io_out(p, 1, v); }
static inline void     nic_outw(uint16_t p, uint16_t v) { sys_io_out(p, 2, v); }
static inline void     nic_outl(uint16_t p, uint32_t v) { sys_io_out(p, 4, v); }
static inline void     nic_sleep_ms(uint32_t ms)        { sys_sleep_ms(ms); }
#else
#include "io.h"
extern void os_sleep_ms(uint32_t ms);

static inline uint8_t  nic_inb(uint16_t p)              { return inb(p); }
static inline uint16_t nic_inw(uint16_t p)              { return inw(p); }
static inline uint32_t nic_inl(uint16_t p)              { return inl(p); }
static inline void     nic_outb(uint16_t p, uint8_t v)  { outb(p, v); }
static inline void     nic_outw(uint16_t p, uint16_t v) { outw(p, v); }
static inline void     nic_outl(uint16_t p, uint32_t v) { outl(p, v); }
static inline void     nic_sleep_ms(uint32_t ms)        { os_sleep_ms(ms); }
#endif

static inline void mem_barrier(void) {
    __asm__ volatile ("lock; addl $0, 0(%%esp)" ::: "memory");
}

/* =========================================================================
 * Intel e1000 / e1000e / I219-LM
 * ========================================================================= */
#define E1000_NUM_RX_DESC 128U
#define E1000_NUM_TX_DESC 64U
#define E1000_BUF_SIZE    2048U

#define E1000_REG_CTRL     0x0000U
#define E1000_REG_STATUS   0x0008U
#define E1000_REG_EERD     0x0014U
#define E1000_REG_CTRL_EXT 0x0018U
#define E1000_REG_ICR      0x00C0U
#define E1000_REG_IMS      0x00D0U
#define E1000_REG_IMC      0x00D8U
#define E1000_REG_RCTL     0x0100U
#define E1000_REG_TCTL     0x0400U
#define E1000_REG_TIPG     0x0410U
#define E1000_REG_IOSFPC   0x0F28U
#define E1000_REG_RDBAL    0x2800U
#define E1000_REG_RDBAH    0x2804U
#define E1000_REG_RDLEN    0x2808U
#define E1000_REG_RDH      0x2810U
#define E1000_REG_RDT      0x2818U
#define E1000_REG_RDTR     0x2820U
#define E1000_REG_RXDCTL   0x2828U
#define E1000_REG_RADV     0x282CU
#define E1000_REG_RXDCTL1  0x2928U
#define E1000_REG_TDBAL    0x3800U
#define E1000_REG_TDBAH    0x3804U
#define E1000_REG_TDLEN    0x3808U
#define E1000_REG_TDH      0x3810U
#define E1000_REG_TDT      0x3818U
#define E1000_REG_TXDCTL   0x3828U
#define E1000_REG_TARC0    0x3840U
#define E1000_REG_TXDCTL1  0x3928U
#define E1000_REG_RXCSUM   0x5000U
#define E1000_REG_RFCTL    0x5008U
#define E1000_REG_MTA      0x5200U
#define E1000_REG_RAL0     0x5400U
#define E1000_REG_RAH0     0x5404U
#define E1000_REG_FEXTNVM11 0x5BBCU

#define E1000_IOSFPC_RDMTS_HEX          0x00010000U
#define E1000_FEXTNVM11_DISABLE_MULR_FIX 0x00002000U
#define E1000_TARC0_CB_MULTIQ_3_REQ     0x30000000U
#define E1000_TARC0_CB_MULTIQ_2_REQ     0x20000000U

typedef struct PACKED {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
} e1000_rx_desc_t;

typedef struct PACKED {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
} e1000_tx_desc_t;

static inline uint32_t e1000_r32(const nic_dev_t *dev, uint32_t reg) {
    return *(volatile uint32_t *)(uintptr_t)(dev->mmio_base + reg);
}

static inline void e1000_w32(const nic_dev_t *dev, uint32_t reg, uint32_t val) {
    *(volatile uint32_t *)(uintptr_t)(dev->mmio_base + reg) = val;
}

static uint16_t e1000_read_eeprom(const nic_dev_t *dev, uint8_t addr) {
    e1000_w32(dev, E1000_REG_EERD, 1U | ((uint32_t)addr << 8));
    for (uint32_t i = 0; i < 100000U; i++) {
        uint32_t v = e1000_r32(dev, E1000_REG_EERD);
        if (v & (1U << 4)) {
            return (uint16_t)((v >> 16) & 0xFFFFU);
        }
    }
    return 0xFFFFU;
}

static bool e1000_mac_invalid(const uint8_t m[6]) {
    bool all_zero = true, all_ff = true;
    for (int i = 0; i < 6; i++) {
        if (m[i] != 0x00U) all_zero = false;
        if (m[i] != 0xFFU) all_ff = false;
    }
    return all_zero || all_ff;
}

static bool e1000_init(nic_dev_t *dev, const pci_nic_info_t *pci) {
    uint32_t mmio = pci_find_mmio_bar(pci);
    if (mmio == 0) {
        return false;
    }
    dev->mmio_base = mmio;
    dev->use_mmio = true;

    bool is_classic = (pci->device_id == 0x100EU || pci->device_id == 0x100FU ||
                       pci->device_id == 0x1004U);
    bool has_eerd   = is_classic || (pci->device_id == 0x10D3U);
    bool is_i219    = pci_is_intel_i219(pci->vendor_id, pci->device_id);

    /* Read MAC from RAL0/RAH0 before reset (preloaded by hardware/BIOS/QEMU) */
    uint32_t ral = e1000_r32(dev, E1000_REG_RAL0);
    uint32_t rah = e1000_r32(dev, E1000_REG_RAH0);
    dev->mac[0] = (uint8_t)(ral & 0xFFU);
    dev->mac[1] = (uint8_t)((ral >> 8) & 0xFFU);
    dev->mac[2] = (uint8_t)((ral >> 16) & 0xFFU);
    dev->mac[3] = (uint8_t)((ral >> 24) & 0xFFU);
    dev->mac[4] = (uint8_t)(rah & 0xFFU);
    dev->mac[5] = (uint8_t)((rah >> 8) & 0xFFU);

    if (e1000_mac_invalid(dev->mac) && has_eerd) {
        uint16_t w0 = e1000_read_eeprom(dev, 0);
        uint16_t w1 = e1000_read_eeprom(dev, 1);
        uint16_t w2 = e1000_read_eeprom(dev, 2);
        dev->mac[0] = (uint8_t)(w0 & 0xFFU);
        dev->mac[1] = (uint8_t)(w0 >> 8);
        dev->mac[2] = (uint8_t)(w1 & 0xFFU);
        dev->mac[3] = (uint8_t)(w1 >> 8);
        dev->mac[4] = (uint8_t)(w2 & 0xFFU);
        dev->mac[5] = (uint8_t)(w2 >> 8);
    }

    if (e1000_mac_invalid(dev->mac)) {
        dev->mac[0] = 0x02U;
        dev->mac[1] = 0x19U;
        dev->mac[2] = 0x00U;
        dev->mac[3] = 0x00U;
        dev->mac[4] = 0x00U;
#ifdef NIC_RING3_SYSCALL
        dev->mac[5] = 0x02U;
#else
        dev->mac[5] = 0x01U;
#endif
    }

    /* Quiesce & drain rings BEFORE MAC reset (prevents I219-LM reset hang) */
    e1000_w32(dev, E1000_REG_IMC, 0xFFFFFFFFU);
    if (is_i219) {
        e1000_w32(dev, E1000_REG_FEXTNVM11,
                  e1000_r32(dev, E1000_REG_FEXTNVM11) | E1000_FEXTNVM11_DISABLE_MULR_FIX);
    }
    e1000_w32(dev, E1000_REG_RCTL, 0U);
    (void)e1000_r32(dev, E1000_REG_STATUS);
    nic_sleep_ms(2U);

    if ((e1000_r32(dev, E1000_REG_TCTL) & (1U << 1)) != 0U &&
        e1000_r32(dev, E1000_REG_TDLEN) != 0U) {
        for (uint32_t w = 0; w < 20U; w++) {
            if (e1000_r32(dev, E1000_REG_TDH) == e1000_r32(dev, E1000_REG_TDT)) {
                break;
            }
            nic_sleep_ms(1U);
        }
    }

    e1000_w32(dev, E1000_REG_TCTL, (1U << 3)); /* PSP, EN=0 */
    (void)e1000_r32(dev, E1000_REG_STATUS);
    nic_sleep_ms(10U);

    /* MAC-only global reset (explicitly clear PHY_RST so copper link stays up) */
    uint32_t rst_ctrl = (e1000_r32(dev, E1000_REG_CTRL) & ~(1U << 31)) | (1U << 26);
    e1000_w32(dev, E1000_REG_CTRL, rst_ctrl);
    nic_sleep_ms(20U);
    for (uint32_t w = 0; w < 100U; w++) {
        if ((e1000_r32(dev, E1000_REG_CTRL) & (1U << 26)) == 0U) {
            break;
        }
        nic_sleep_ms(1U);
    }

    e1000_w32(dev, E1000_REG_IMC, 0xFFFFFFFFU);
    (void)e1000_r32(dev, E1000_REG_ICR);

    /* Post-reset I219-LM / PCH-SPT errata workarounds */
    if (is_i219) {
        e1000_w32(dev, E1000_REG_FEXTNVM11,
                  e1000_r32(dev, E1000_REG_FEXTNVM11) | E1000_FEXTNVM11_DISABLE_MULR_FIX);
        e1000_w32(dev, E1000_REG_IOSFPC,
                  e1000_r32(dev, E1000_REG_IOSFPC) | E1000_IOSFPC_RDMTS_HEX);
    }

    /* Link up (SLU), clear LRST/ILOS/FRCSPD/FRCDPX/RFCE/TFCE/VME/PHY_RST */
    uint32_t ctrl = e1000_r32(dev, E1000_REG_CTRL);
    ctrl |= (1U << 6); /* SLU */
    ctrl &= ~((1U << 3) | (1U << 7) | (1U << 11) | (1U << 12) |
              (1U << 27) | (1U << 28) | (1U << 30) | (1U << 31));
    e1000_w32(dev, E1000_REG_CTRL, ctrl);

    /* Signal Intel ME/firmware on I219-LM/PCH that OS driver has taken control */
    e1000_w32(dev, E1000_REG_CTRL_EXT, e1000_r32(dev, E1000_REG_CTRL_EXT) | (1U << 28));

    /* Force legacy 16-byte RX descriptors and immediate descriptor write-back */
    e1000_w32(dev, E1000_REG_RFCTL, 0U);
    e1000_w32(dev, E1000_REG_RXCSUM, 0U);
    e1000_w32(dev, E1000_REG_RDTR, 0U);
    e1000_w32(dev, E1000_REG_RADV, 0U);

    /* Program MAC into RAL0/RAH0 */
    ral = (uint32_t)dev->mac[0] |
          ((uint32_t)dev->mac[1] << 8) |
          ((uint32_t)dev->mac[2] << 16) |
          ((uint32_t)dev->mac[3] << 24);
    rah = (uint32_t)dev->mac[4] |
          ((uint32_t)dev->mac[5] << 8) |
          (1U << 31); /* AV */
    e1000_w32(dev, E1000_REG_RAL0, ral);
    e1000_w32(dev, E1000_REG_RAH0, rah);

    uint32_t mta_dwords = is_classic ? 128U : 32U;
    for (uint32_t i = 0; i < mta_dwords; i++) {
        e1000_w32(dev, E1000_REG_MTA + i * 4U, 0U);
    }

    /* DMA Layout:
     * +0x0000: 128 RX descs (2048B)
     * +0x0800: 64  TX descs (1024B)
     * +0x1000: 128 * 2048B RX buffers (256 KB)
     * +0x41000: 64 * 2048B TX buffers (128 KB) */
    volatile e1000_rx_desc_t *rxd = (volatile e1000_rx_desc_t *)(dev->dma_base + 0x0000U);
    volatile e1000_tx_desc_t *txd = (volatile e1000_tx_desc_t *)(dev->dma_base + 0x0800U);
    uintptr_t rx_bufs = dev->dma_base + 0x1000U;
    uintptr_t tx_bufs = dev->dma_base + 0x41000U;

    for (uint32_t i = 0; i < E1000_NUM_RX_DESC; i++) {
        rxd[i].addr = (uint64_t)(rx_bufs + i * E1000_BUF_SIZE);
        rxd[i].length = 0;
        rxd[i].checksum = 0;
        rxd[i].status = 0;
        rxd[i].errors = 0;
        rxd[i].special = 0;
    }
    for (uint32_t i = 0; i < E1000_NUM_TX_DESC; i++) {
        txd[i].addr = (uint64_t)(tx_bufs + i * E1000_BUF_SIZE);
        txd[i].length = 0;
        txd[i].cso = 0;
        txd[i].cmd = 0;
        txd[i].status = 1U; /* DD=1: descriptor initially owned by software */
        txd[i].css = 0;
        txd[i].special = 0;
    }
    mem_barrier();

    e1000_w32(dev, E1000_REG_RDBAL, (uint32_t)(dev->dma_base + 0x0000U));
    e1000_w32(dev, E1000_REG_RDBAH, 0U);
    e1000_w32(dev, E1000_REG_RDLEN, E1000_NUM_RX_DESC * sizeof(e1000_rx_desc_t));
    e1000_w32(dev, E1000_REG_RDH, 0U);
    e1000_w32(dev, E1000_REG_RDT, 0U);
    dev->rx_cur = 0U;

    e1000_w32(dev, E1000_REG_TDBAL, (uint32_t)(dev->dma_base + 0x0800U));
    e1000_w32(dev, E1000_REG_TDBAH, 0U);
    e1000_w32(dev, E1000_REG_TDLEN, E1000_NUM_TX_DESC * sizeof(e1000_tx_desc_t));
    e1000_w32(dev, E1000_REG_TDH, 0U);
    e1000_w32(dev, E1000_REG_TDT, 0U);
    dev->tx_cur = 0U;

    /* Descriptor control thresholds (critical for I219-LM / e1000e DD write-back) */
    if (is_classic) {
        e1000_w32(dev, E1000_REG_RXDCTL, (1U << 24) | (1U << 16));
        e1000_w32(dev, E1000_REG_TXDCTL, (1U << 24) | (1U << 16) | (1U << 8) | 0x1FU);
    } else {
        uint32_t rxdctl = (1U << 25) | (1U << 24) | (1U << 16);
        uint32_t txdctl = (1U << 25) | (1U << 24) | (1U << 22) | (1U << 16) | (1U << 8) | 0x1FU;
        e1000_w32(dev, E1000_REG_RXDCTL, rxdctl);
        e1000_w32(dev, E1000_REG_RXDCTL1, rxdctl);
        e1000_w32(dev, E1000_REG_TXDCTL, txdctl);
        e1000_w32(dev, E1000_REG_TXDCTL1, txdctl);

        uint32_t tarc0 = (e1000_r32(dev, E1000_REG_TARC0) & ~0x7FU) | (1U << 10) | 3U;
        if (is_i219) {
            tarc0 = (tarc0 & ~E1000_TARC0_CB_MULTIQ_3_REQ) | E1000_TARC0_CB_MULTIQ_2_REQ;
        }
        e1000_w32(dev, E1000_REG_TARC0, tarc0);
    }

    /* Enable RX (2048B buffer, promiscuous/broadcast/CRC strip, without SBP) */
    e1000_w32(dev, E1000_REG_RCTL,
              (1U << 1) | (1U << 3) | (1U << 4) | (1U << 15) | (1U << 26));

    /* Arm RDT strictly after RCTL.EN is active */
    e1000_w32(dev, E1000_REG_RDT, E1000_NUM_RX_DESC - 1U);

    /* Enable TX (EN | PSP | CT=15 | COLD=63 | RTLC) */
    e1000_w32(dev, E1000_REG_TCTL,
              (1U << 1) | (1U << 3) | (0x0FU << 4) | (0x3FU << 12) | (1U << 24));
    e1000_w32(dev, E1000_REG_TIPG, 0x00602008U);
    (void)e1000_r32(dev, E1000_REG_STATUS);

    return true;
}

static bool e1000_send(nic_dev_t *dev, const void *frame, uint32_t len) {
    if (len == 0U || len > 1514U) return false;
    volatile e1000_tx_desc_t *txd = (volatile e1000_tx_desc_t *)(dev->dma_base + 0x0800U);
    uint32_t cur = dev->tx_cur;

    if ((txd[cur].status & 1U) == 0U) {
        return false; /* TX ring full */
    }

    uintptr_t buf = dev->dma_base + 0x41000U + cur * E1000_BUF_SIZE;
    memcpy((void *)buf, frame, len);
    if (len < 60U) {
        memset((void *)(buf + len), 0, 60U - len);
        len = 60U;
    }

    txd[cur].length = (uint16_t)len;
    txd[cur].cmd    = (1U << 0) | (1U << 1) | (1U << 3); /* EOP | IFCS | RS */
    txd[cur].status = 0U;
    mem_barrier();

    cur = (cur + 1U) % E1000_NUM_TX_DESC;
    dev->tx_cur = cur;
    e1000_w32(dev, E1000_REG_TDT, cur);
    return true;
}

static uint32_t e1000_recv(nic_dev_t *dev, void *out_buf, uint32_t max_len) {
    volatile e1000_rx_desc_t *rxd = (volatile e1000_rx_desc_t *)(dev->dma_base + 0x0000U);

    for (uint32_t attempts = 0U; attempts < E1000_NUM_RX_DESC; attempts++) {
        uint32_t cur = dev->rx_cur;
        uint8_t status = rxd[cur].status;
        if ((status & 1U) == 0U) {
            return 0U;
        }

        uint32_t len = rxd[cur].length;
        uint8_t errors = rxd[cur].errors;
        uint32_t copy_len = 0U;
        if ((status & 2U) != 0U && (errors & 0x97U) == 0U && len > 0U) {
            copy_len = (len < max_len) ? len : max_len;
            uintptr_t buf = dev->dma_base + 0x1000U + cur * E1000_BUF_SIZE;
            memcpy(out_buf, (const void *)buf, copy_len);
        }

        rxd[cur].length = 0U;
        rxd[cur].errors = 0U;
        rxd[cur].status = 0U;
        mem_barrier();
        e1000_w32(dev, E1000_REG_RDT, cur);
        dev->rx_cur = (cur + 1U) % E1000_NUM_RX_DESC;

        if (copy_len > 0U) {
            return copy_len;
        }
    }
    return 0U;
}

/* =========================================================================
 * Realtek RTL8139 (I/O Port Based)
 * ========================================================================= */
#define RTL8139_RX_BUF_BYTES 8192U

static bool rtl8139_init(nic_dev_t *dev, const pci_nic_info_t *pci) {
    uint16_t io = 0;
    for (int i = 0; i < 6; i++) {
        if (pci->bar[i] & 1U) {
            io = (uint16_t)(pci->bar[i] & ~0x3U);
            break;
        }
    }
    if (io == 0) return false;
    dev->io_base = io;
    dev->use_mmio = false;

    nic_outb(io + 0x52U, 0x00U); /* Power on */
    nic_outb(io + 0x37U, 0x10U); /* Software reset */
    for (uint32_t i = 0; i < 500U; i++) {
        if ((nic_inb(io + 0x37U) & 0x10U) == 0U) break;
        nic_sleep_ms(1U);
    }

    for (int i = 0; i < 6; i++) {
        dev->mac[i] = nic_inb((uint16_t)(io + i));
    }

    memset((void *)dev->dma_base, 0, 0x6000U);
    nic_outl(io + 0x30U, (uint32_t)dev->dma_base); /* RBSTART */
    nic_outw(io + 0x3CU, 0x0000U);               /* IMR: polling mode */
    nic_outw(io + 0x3EU, 0xFFFFU);               /* Clear ISR */
    nic_outb(io + 0x37U, 0x0CU);                 /* Enable RE | TE first */
    /* RCR: AB|AM|APM|AAP|WRAP (0x8F) with 8K+16 ring */
    nic_outl(io + 0x44U, 0x0000008FU);
    nic_outl(io + 0x40U, 0x03000700U);           /* TCR: IFG + Max DMA burst */
    nic_outw(io + 0x38U, 0xFFF0U);               /* CAPR: flushes QEMU net queue */

    dev->rx_off = 0U;
    dev->tx_cur = 0U;
    for (int i = 0; i < 4; i++) dev->tx_used[i] = false;
    return true;
}

static bool rtl8139_send(nic_dev_t *dev, const void *frame, uint32_t len) {
    if (len == 0U || len > 1514U) return false;
    uint16_t io = dev->io_base;
    uint32_t slot = dev->tx_cur;

    if (dev->tx_used[slot]) {
        uint32_t tsd = nic_inl((uint16_t)(io + 0x10U + slot * 4U));
        if ((tsd & (1U << 13)) == 0U) {
            return false; /* OWN=0: NIC still transmitting this slot */
        }
    }

    uintptr_t buf = dev->dma_base + 0x4000U + slot * 2048U;
    memcpy((void *)buf, frame, len);
    if (len < 60U) {
        memset((void *)(buf + len), 0, 60U - len);
        len = 60U;
    }
    mem_barrier();

    nic_outl((uint16_t)(io + 0x20U + slot * 4U), (uint32_t)buf);
    nic_outl((uint16_t)(io + 0x10U + slot * 4U), len & 0x1FFFU);
    dev->tx_used[slot] = true;
    dev->tx_cur = (slot + 1U) & 3U;
    return true;
}

static uint32_t rtl8139_recv(nic_dev_t *dev, void *out_buf, uint32_t max_len) {
    uint16_t io = dev->io_base;
    if (nic_inb(io + 0x37U) & 0x01U) { /* BUFE=1: empty */
        return 0U;
    }

    const uint8_t *rx_ring = (const uint8_t *)dev->dma_base;
    uint32_t off = dev->rx_off;
    uint32_t hdr = *(const volatile uint32_t *)(rx_ring + off);
    uint16_t status  = (uint16_t)(hdr & 0xFFFFU);
    uint16_t pkt_len = (uint16_t)((hdr >> 16) & 0xFFFFU);

    if ((status & 1U) == 0U || pkt_len < 4U || pkt_len > 1536U) {
        /* Corrupt ring state: reset RX */
        nic_outb(io + 0x37U, 0x08U); /* TE only */
        dev->rx_off = 0U;
        nic_outb(io + 0x37U, 0x0CU); /* RE | TE */
        nic_outw(io + 0x38U, 0xFFF0U);
        return 0U;
    }

    uint32_t payload_len = (uint32_t)pkt_len - 4U; /* strip 4-byte FCS */
    uint32_t copy_len = (payload_len < max_len) ? payload_len : max_len;
    memcpy(out_buf, rx_ring + off + 4U, copy_len);

    off = (off + pkt_len + 4U + 3U) & ~3U;
    if (off >= RTL8139_RX_BUF_BYTES) {
        off -= RTL8139_RX_BUF_BYTES;
    }
    dev->rx_off = off;
    nic_outw(io + 0x38U, (uint16_t)(off - 16U));
    nic_outw(io + 0x3EU, 0xFFFFU);
    return copy_len;
}

/* =========================================================================
 * Realtek RTL8168 / RTL8169 (Descriptor Ring)
 * ========================================================================= */
#define RTL8169_NUM_RX 64U
#define RTL8169_NUM_TX 32U

typedef struct PACKED {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
} rtl8169_desc_t;

static uint8_t rtl8169_r8(const nic_dev_t *dev, uint16_t reg) {
    if (dev->use_mmio) return *(volatile uint8_t *)(uintptr_t)(dev->mmio_base + reg);
    return nic_inb(dev->io_base + reg);
}

static void rtl8169_w8(const nic_dev_t *dev, uint16_t reg, uint8_t v) {
    if (dev->use_mmio) *(volatile uint8_t *)(uintptr_t)(dev->mmio_base + reg) = v;
    else nic_outb(dev->io_base + reg, v);
}

static void rtl8169_w16(const nic_dev_t *dev, uint16_t reg, uint16_t v) {
    if (dev->use_mmio) *(volatile uint16_t *)(uintptr_t)(dev->mmio_base + reg) = v;
    else nic_outw(dev->io_base + reg, v);
}

static void rtl8169_w32(const nic_dev_t *dev, uint16_t reg, uint32_t v) {
    if (dev->use_mmio) *(volatile uint32_t *)(uintptr_t)(dev->mmio_base + reg) = v;
    else nic_outl(dev->io_base + reg, v);
}

static bool rtl8169_init(nic_dev_t *dev, const pci_nic_info_t *pci) {
    uint32_t mmio = 0;
    uint16_t io = 0;
    int order[3] = {2, 1, 0};
    for (int k = 0; k < 3; k++) {
        uint32_t b = pci->bar[order[k]];
        if (b != 0 && (b & 1U) == 0U) {
            mmio = b & ~0xFU;
            break;
        }
    }
    if (mmio == 0) {
        for (int i = 0; i < 6; i++) {
            if (pci->bar[i] & 1U) {
                io = (uint16_t)(pci->bar[i] & ~0x3U);
                break;
            }
        }
    }
    if (mmio == 0 && io == 0) return false;
    dev->mmio_base = mmio;
    dev->io_base = io;
    dev->use_mmio = (mmio != 0);

    rtl8169_w8(dev, 0x37U, 0x10U); /* Reset */
    for (uint32_t i = 0; i < 500U; i++) {
        if ((rtl8169_r8(dev, 0x37U) & 0x10U) == 0U) break;
        nic_sleep_ms(1U);
    }

    for (int i = 0; i < 6; i++) {
        dev->mac[i] = rtl8169_r8(dev, (uint16_t)i);
    }

    rtl8169_w8(dev, 0x50U, 0xC0U); /* Unlock config */
    rtl8169_w16(dev, 0x3CU, 0x0000U); /* IMR=0 */
    rtl8169_w16(dev, 0x3EU, 0xFFFFU); /* Clear ISR */

    volatile rtl8169_desc_t *rxd = (volatile rtl8169_desc_t *)(dev->dma_base + 0x0000U);
    volatile rtl8169_desc_t *txd = (volatile rtl8169_desc_t *)(dev->dma_base + 0x1000U);
    uintptr_t rx_bufs = dev->dma_base + 0x2000U;
    uintptr_t tx_bufs = dev->dma_base + 0x22000U;

    for (uint32_t i = 0; i < RTL8169_NUM_RX; i++) {
        uint32_t eor = (i == RTL8169_NUM_RX - 1U) ? (1U << 30) : 0U;
        rxd[i].opts1 = (1U << 31) | eor | 2048U; /* OWN=1 */
        rxd[i].opts2 = 0U;
        rxd[i].addr  = (uint64_t)(rx_bufs + i * 2048U);
    }
    for (uint32_t i = 0; i < RTL8169_NUM_TX; i++) {
        uint32_t eor = (i == RTL8169_NUM_TX - 1U) ? (1U << 30) : 0U;
        txd[i].opts1 = eor; /* OWN=0 */
        txd[i].opts2 = 0U;
        txd[i].addr  = (uint64_t)(tx_bufs + i * 2048U);
    }
    mem_barrier();

    rtl8169_w32(dev, 0xE4U, (uint32_t)(dev->dma_base + 0x0000U)); /* RDSAR low */
    rtl8169_w32(dev, 0xE8U, 0U);
    rtl8169_w32(dev, 0x20U, (uint32_t)(dev->dma_base + 0x1000U)); /* TNPDS low */
    rtl8169_w32(dev, 0x24U, 0U);
    rtl8169_w16(dev, 0xDAU, 0x3FFFU); /* RxMaxSize */
    rtl8169_w8(dev, 0xECU, 0x3FU);    /* TxMaxSize */
    rtl8169_w32(dev, 0x44U, 0x0000E70FU); /* RCR */
    rtl8169_w32(dev, 0x40U, 0x03000700U); /* TCR */
    rtl8169_w8(dev, 0x37U, 0x0CU);    /* RE | TE */
    rtl8169_w8(dev, 0x50U, 0x00U);    /* Lock config */

    dev->rx_cur = 0U;
    dev->tx_cur = 0U;
    return true;
}

static bool rtl8169_send(nic_dev_t *dev, const void *frame, uint32_t len) {
    if (len == 0U || len > 1514U) return false;
    volatile rtl8169_desc_t *txd = (volatile rtl8169_desc_t *)(dev->dma_base + 0x1000U);
    uint32_t cur = dev->tx_cur;
    if (txd[cur].opts1 & (1U << 31)) {
        return false; /* Still owned by NIC */
    }
    uintptr_t buf = dev->dma_base + 0x22000U + cur * 2048U;
    memcpy((void *)buf, frame, len);
    if (len < 60U) {
        memset((void *)(buf + len), 0, 60U - len);
        len = 60U;
    }
    uint32_t eor = (cur == RTL8169_NUM_TX - 1U) ? (1U << 30) : 0U;
    txd[cur].opts2 = 0U;
    mem_barrier();
    txd[cur].opts1 = (1U << 31) | eor | (1U << 29) | (1U << 28) | (len & 0xFFFFU);
    mem_barrier();
    rtl8169_w8(dev, 0x38U, 0x40U); /* TPPOLL NPQ */
    dev->tx_cur = (cur + 1U) % RTL8169_NUM_TX;
    return true;
}

static uint32_t rtl8169_recv(nic_dev_t *dev, void *out_buf, uint32_t max_len) {
    volatile rtl8169_desc_t *rxd = (volatile rtl8169_desc_t *)(dev->dma_base + 0x0000U);
    uint32_t cur = dev->rx_cur;
    uint32_t opts1 = rxd[cur].opts1;
    if (opts1 & (1U << 31)) {
        return 0U; /* Still owned by NIC */
    }
    uint32_t pkt_len = opts1 & 0x3FFFU;
    uint32_t copy_len = 0U;
    if (pkt_len > 4U && pkt_len <= 1536U) {
        uint32_t payload_len = pkt_len - 4U;
        copy_len = (payload_len < max_len) ? payload_len : max_len;
        uintptr_t buf = dev->dma_base + 0x2000U + cur * 2048U;
        memcpy(out_buf, (const void *)buf, copy_len);
    }
    uint32_t eor = (cur == RTL8169_NUM_RX - 1U) ? (1U << 30) : 0U;
    rxd[cur].opts2 = 0U;
    mem_barrier();
    rxd[cur].opts1 = (1U << 31) | eor | 2048U;
    mem_barrier();
    dev->rx_cur = (cur + 1U) % RTL8169_NUM_RX;
    return copy_len;
}

/* =========================================================================
 * Public Dispatch API
 * ========================================================================= */
bool nic_init(nic_dev_t *dev, const pci_nic_info_t *pci, uintptr_t dma_base) {
    memset(dev, 0, sizeof(*dev));
    if (!pci || !pci->found) return false;
    dev->nic_type = pci->nic_type;
    dev->dma_base = dma_base;

    bool ok = false;
    if (pci->nic_type == NIC_TYPE_E1000) {
        ok = e1000_init(dev, pci);
    } else if (pci->nic_type == NIC_TYPE_RTL8139) {
        ok = rtl8139_init(dev, pci);
    } else if (pci->nic_type == NIC_TYPE_RTL8169) {
        ok = rtl8169_init(dev, pci);
    }
    dev->ready = ok;
    return ok;
}

bool nic_send(nic_dev_t *dev, const void *frame, uint32_t len) {
    if (!dev || !dev->ready) return false;
    if (dev->nic_type == NIC_TYPE_E1000)   return e1000_send(dev, frame, len);
    if (dev->nic_type == NIC_TYPE_RTL8139) return rtl8139_send(dev, frame, len);
    if (dev->nic_type == NIC_TYPE_RTL8169) return rtl8169_send(dev, frame, len);
    return false;
}

uint32_t nic_recv(nic_dev_t *dev, void *out_buf, uint32_t max_len) {
    if (!dev || !dev->ready) return 0U;
    if (dev->nic_type == NIC_TYPE_E1000)   return e1000_recv(dev, out_buf, max_len);
    if (dev->nic_type == NIC_TYPE_RTL8139) return rtl8139_recv(dev, out_buf, max_len);
    if (dev->nic_type == NIC_TYPE_RTL8169) return rtl8169_recv(dev, out_buf, max_len);
    return 0U;
}

bool nic_link_status(const nic_dev_t *dev, uint32_t *speed_mbps, bool *full_duplex) {
    if (speed_mbps) *speed_mbps = 0U;
    if (full_duplex) *full_duplex = false;
    if (!dev || !dev->ready) return false;

    if (dev->nic_type == NIC_TYPE_E1000) {
        uint32_t st = e1000_r32(dev, E1000_REG_STATUS);
        bool up = (st & 2U) != 0U;
        if (full_duplex) *full_duplex = (st & 1U) != 0U;
        if (speed_mbps) {
            uint32_t spd = (st >> 6) & 3U;
            *speed_mbps = (spd == 0U) ? 10U : ((spd == 1U) ? 100U : 1000U);
        }
        return up;
    }
    if (dev->nic_type == NIC_TYPE_RTL8139) {
        if (speed_mbps) *speed_mbps = 100U;
        if (full_duplex) *full_duplex = true;
        return true;
    }
    if (dev->nic_type == NIC_TYPE_RTL8169) {
        if (speed_mbps) *speed_mbps = 1000U;
        if (full_duplex) *full_duplex = true;
        return true;
    }
    return false;
}

void nic_get_debug(const nic_dev_t *dev, nic_debug_info_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!dev) return;

    if (dev->nic_type == NIC_TYPE_E1000 && dev->mmio_base != 0U) {
        out->mmio_base = dev->mmio_base;
        out->ctrl      = e1000_r32(dev, E1000_REG_CTRL);
        out->status    = e1000_r32(dev, E1000_REG_STATUS);
        out->rdh       = (uint16_t)(e1000_r32(dev, E1000_REG_RDH) & 0xFFFFU);
        out->rdt       = (uint16_t)(e1000_r32(dev, E1000_REG_RDT) & 0xFFFFU);
        out->tdh       = (uint16_t)(e1000_r32(dev, E1000_REG_TDH) & 0xFFFFU);
        out->tdt       = (uint16_t)(e1000_r32(dev, E1000_REG_TDT) & 0xFFFFU);
    } else {
        out->mmio_base = dev->use_mmio ? dev->mmio_base : (uint32_t)dev->io_base;
    }
}
