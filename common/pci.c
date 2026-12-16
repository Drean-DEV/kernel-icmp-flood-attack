#include "pci.h"
#include "io.h"
#include "string.h"

#define PCI_CONFIG_ADDR 0xCF8
#define PCI_CONFIG_DATA 0xCFC

static uint32_t pci_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return 0x80000000U |
           ((uint32_t)bus << 16) |
           ((uint32_t)(slot & 0x1FU) << 11) |
           ((uint32_t)(func & 0x07U) << 8) |
           ((uint32_t)offset & 0xFCU);
}

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    outl(PCI_CONFIG_ADDR, pci_addr(bus, slot, func, offset));
    return inl(PCI_CONFIG_DATA);
}

void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val) {
    outl(PCI_CONFIG_ADDR, pci_addr(bus, slot, func, offset));
    outl(PCI_CONFIG_DATA, val);
}

uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t v = pci_read32(bus, slot, func, offset);
    return (uint16_t)((v >> ((offset & 2U) * 8U)) & 0xFFFFU);
}

void pci_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t val) {
    uint32_t old = pci_read32(bus, slot, func, offset);
    uint32_t shift = (offset & 2U) * 8U;
    uint32_t mask = 0xFFFFU << shift;
    uint32_t nv = (old & ~mask) | ((uint32_t)val << shift);
    pci_write32(bus, slot, func, offset, nv);
}

bool pci_is_intel_i219(uint16_t vid, uint16_t did) {
    if (vid != 0x8086U) {
        return false;
    }
    switch (did) {
    case 0x156FU: case 0x1570U: case 0x15B7U: case 0x15B8U:
    case 0x15B9U: case 0x15BBU: case 0x15BCU: case 0x15BDU:
    case 0x15BEU: case 0x15D6U: case 0x15D7U: case 0x15D8U:
    case 0x15DFU: case 0x15E0U: case 0x15E1U: case 0x15E2U:
    case 0x15E3U: case 0x15F4U: case 0x15F9U: case 0x15FAU:
    case 0x15FBU: case 0x15FCU: case 0x0D4CU: case 0x0D4DU:
    case 0x0D4EU: case 0x0D4FU: case 0x0DC5U: case 0x0DC6U:
    case 0x0DC7U: case 0x0DC8U: case 0x1A1CU: case 0x1A1DU:
    case 0x1A1EU: case 0x1A1FU: case 0x550AU: case 0x550BU:
    case 0x550CU: case 0x550DU: case 0x550EU: case 0x550FU:
        return true;
    default:
        return false;
    }
}

static nic_type_t classify_nic(uint16_t vid, uint16_t did, char *name_out, size_t nsz) {
    if (vid == 0x8086U) {
        if (did == 0x15D7U) {
            snprintf(name_out, nsz, "Intel I219-LM (e1000e)");
            return NIC_TYPE_E1000;
        }
        if (did == 0x15D8U) {
            snprintf(name_out, nsz, "Intel I219-V (e1000e)");
            return NIC_TYPE_E1000;
        }
        if (pci_is_intel_i219(vid, did)) {
            snprintf(name_out, nsz, "Intel I219 (e1000e)");
            return NIC_TYPE_E1000;
        }
        switch (did) {
        case 0x100EU:
        case 0x100FU:
        case 0x1004U:
        case 0x10D3U:
        case 0x10EAU:
        case 0x10F5U:
        case 0x1502U:
        case 0x1503U:
        case 0x1533U:
        case 0x1539U:
        case 0x153AU:
        case 0x153BU:
        case 0x155AU:
        case 0x15A0U:
        case 0x15A2U:
        case 0x15A3U:
            snprintf(name_out, nsz, "Intel e1000/e1000e");
            return NIC_TYPE_E1000;
        default:
            snprintf(name_out, nsz, "Intel Eth (e1000?)");
            return NIC_TYPE_E1000;
        }
    }
    if (vid == 0x10ECU) {
        if (did == 0x8139U) {
            snprintf(name_out, nsz, "Realtek RTL8139");
            return NIC_TYPE_RTL8139;
        }
        if (did == 0x8168U || did == 0x8169U || did == 0x8136U ||
            did == 0x8129U || did == 0x8161U || did == 0x8167U) {
            snprintf(name_out, nsz, "Realtek RTL8168/8169");
            return NIC_TYPE_RTL8169;
        }
    }
    snprintf(name_out, nsz, "Unknown NIC");
    return NIC_TYPE_UNKNOWN;
}

bool pci_find_nic(pci_nic_info_t *out) {
    memset(out, 0, sizeof(*out));
    out->nic_type = NIC_TYPE_NONE;

    pci_nic_info_t fallback_unknown;
    memset(&fallback_unknown, 0, sizeof(fallback_unknown));

    for (uint16_t bus = 0; bus < 256; bus++) {
        for (uint8_t slot = 0; slot < 32; slot++) {
            uint32_t id0 = pci_read32((uint8_t)bus, slot, 0, 0x00);
            if ((id0 & 0xFFFFU) == 0xFFFFU) {
                continue;
            }
            uint8_t hdr_type = (uint8_t)((pci_read32((uint8_t)bus, slot, 0, 0x0C) >> 16) & 0xFFU);
            uint8_t max_func = (hdr_type & 0x80U) ? 8 : 1;

            for (uint8_t func = 0; func < max_func; func++) {
                uint32_t id = pci_read32((uint8_t)bus, slot, func, 0x00);
                uint16_t vid = (uint16_t)(id & 0xFFFFU);
                uint16_t did = (uint16_t)((id >> 16) & 0xFFFFU);
                if (vid == 0xFFFFU) {
                    continue;
                }
                uint32_t class_reg = pci_read32((uint8_t)bus, slot, func, 0x08);
                uint8_t base_class = (uint8_t)((class_reg >> 24) & 0xFFU);
                uint8_t sub_class  = (uint8_t)((class_reg >> 16) & 0xFFU);
                if (base_class == 0x02U && sub_class == 0x00U) {
                    pci_nic_info_t cand;
                    memset(&cand, 0, sizeof(cand));
                    cand.found = true;
                    cand.bus = (uint8_t)bus;
                    cand.slot = slot;
                    cand.func = func;
                    cand.vendor_id = vid;
                    cand.device_id = did;
                    for (int b = 0; b < 6; b++) {
                        cand.bar[b] = pci_read32((uint8_t)bus, slot, func, (uint8_t)(0x10 + b * 4));
                    }
                    cand.irq_line = (uint8_t)(pci_read32((uint8_t)bus, slot, func, 0x3C) & 0xFFU);
                    cand.nic_type = (uint32_t)classify_nic(vid, did, cand.name, sizeof(cand.name));
                    if (cand.nic_type != NIC_TYPE_UNKNOWN) {
                        *out = cand;
                        return true;
                    }
                    if (!fallback_unknown.found) {
                        fallback_unknown = cand;
                    }
                }
            }
        }
    }

    if (fallback_unknown.found) {
        *out = fallback_unknown;
        return true;
    }
    snprintf(out->name, sizeof(out->name), "No NIC Found");
    return false;
}

uint32_t pci_find_mmio_bar(const pci_nic_info_t *nic) {
    if (!nic || !nic->found) return 0U;
    for (int i = 0; i < 6; i++) {
        uint32_t b = nic->bar[i];
        if (b == 0U || (b & 1U) != 0U) {
            continue;
        }
        if ((b & 0x6U) == 0x4U) {
            if (i + 1 < 6 && nic->bar[i + 1] == 0U && (b & ~0xFU) != 0U) {
                return b & ~0xFU;
            }
            i++;
        } else if ((b & ~0xFU) != 0U) {
            return b & ~0xFU;
        }
    }
    return 0U;
}

void pci_enable_busmaster(const pci_nic_info_t *nic) {
    if (!nic || !nic->found) return;

    /* Ensure device is in D0 power state via PCI Power Management capability */
    uint16_t status = pci_read16(nic->bus, nic->slot, nic->func, 0x06U);
    if (status & 0x0010U) {
        uint8_t cap_ptr = (uint8_t)(pci_read32(nic->bus, nic->slot, nic->func, 0x34U) & 0xFCU);
        for (int hops = 0; hops < 48 && cap_ptr >= 0x40U; hops++) {
            uint32_t hdr = pci_read32(nic->bus, nic->slot, nic->func, cap_ptr);
            uint8_t cap_id = (uint8_t)(hdr & 0xFFU);
            uint8_t next   = (uint8_t)((hdr >> 8) & 0xFCU);
            if (cap_id == 0x01U) {
                uint16_t pmcsr = pci_read16(nic->bus, nic->slot, nic->func, (uint8_t)(cap_ptr + 4U));
                if ((pmcsr & 0x0003U) != 0U) {
                    pmcsr = (uint16_t)((pmcsr & ~0x0003U) | 0x8000U);
                    pci_write16(nic->bus, nic->slot, nic->func, (uint8_t)(cap_ptr + 4U), pmcsr);
                    /* PCI PM spec requires >= 10ms recovery delay after D3hot->D0 before MMIO */
                    for (uint32_t i = 0; i < 15000U; i++) {
                        io_wait();
                    }
                }
                break;
            }
            cap_ptr = next;
        }
    }

    uint16_t cmd = pci_read16(nic->bus, nic->slot, nic->func, 0x04U);
    cmd |= 0x0407U; /* I/O Space | Memory Space | Bus Master | Interrupt Disable */
    pci_write16(nic->bus, nic->slot, nic->func, 0x04U, cmd);
}
