#ifndef COMMON_NIC_H
#define COMMON_NIC_H

#include "types.h"
#include "pci.h"

#define NIC_RX_MAX_FRAME 1600U

typedef struct {
    bool      ready;
    uint32_t  nic_type;
    uint32_t  mmio_base;
    uint16_t  io_base;
    bool      use_mmio;
    uint8_t   mac[6];
    uintptr_t dma_base;

    /* Ring state */
    uint32_t  rx_cur;
    uint32_t  tx_cur;
    uint32_t  rx_off;      /* RTL8139 ring offset */
    bool      tx_used[4];  /* RTL8139 TX slot tracking */
} nic_dev_t;

typedef struct {
    uint32_t mmio_base;
    uint32_t ctrl;
    uint32_t status;
    uint16_t rdh;
    uint16_t rdt;
    uint16_t tdh;
    uint16_t tdt;
} nic_debug_info_t;

bool     nic_init(nic_dev_t *dev, const pci_nic_info_t *pci, uintptr_t dma_base);
bool     nic_send(nic_dev_t *dev, const void *frame, uint32_t len);
uint32_t nic_recv(nic_dev_t *dev, void *out_buf, uint32_t max_len);
bool     nic_link_status(const nic_dev_t *dev, uint32_t *speed_mbps, bool *full_duplex);
void     nic_get_debug(const nic_dev_t *dev, nic_debug_info_t *out);

#endif /* COMMON_NIC_H */
