#ifndef COMMON_PCI_H
#define COMMON_PCI_H

#include "types.h"

typedef enum {
    NIC_TYPE_NONE = 0,
    NIC_TYPE_E1000,
    NIC_TYPE_RTL8139,
    NIC_TYPE_RTL8169,
    NIC_TYPE_UNKNOWN
} nic_type_t;

typedef struct {
    bool     found;
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t bar[6];
    uint8_t  irq_line;
    uint32_t nic_type; /* nic_type_t */
    char     name[32];
} pci_nic_info_t;

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val);
uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t val);

bool     pci_is_intel_i219(uint16_t vid, uint16_t did);
bool     pci_find_nic(pci_nic_info_t *out);
uint32_t pci_find_mmio_bar(const pci_nic_info_t *nic);
void     pci_enable_busmaster(const pci_nic_info_t *nic);

#endif /* COMMON_PCI_H */
