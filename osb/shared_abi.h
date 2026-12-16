#ifndef OSB_SHARED_ABI_H
#define OSB_SHARED_ABI_H

#include "../common/types.h"

/* Syscall numbers (int 0x80) */
#define SYS_GET_TICKS_MS      1U
#define SYS_GET_NIC_INFO      2U
#define SYS_IO_IN             3U
#define SYS_IO_OUT            4U
#define SYS_REPORT_STATS      5U
#define SYS_PCI_BUSMASTER     6U
#define SYS_LOG               7U
#define SYS_SLEEP_MS          8U

/* User-space virtual memory layout (Ring 3 accessible) */
#define OSB_USER_CODE_BASE    0x00400000U
#define OSB_USER_CODE_SIZE    0x00100000U /* 1 MB: 0x00400000..0x004FFFFF */
#define OSB_USER_STACK_TOP    0x004FFFF0U

#define OSB_USER_BURST_PAGE   0x00580000U /* 4 KB: 0x00580000..0x00580FFF */
#define OSB_USER_BURST_BUF    0x00580800U /* 16 * 128B = 2048B -> ends at 0x00581000 (UNMAPPED GUARD) */
#define OSB_USER_BURST_GUARD  0x00581000U
#define OSB_USER_BURST_SLOTS  16U

#define OSB_USER_DMA_BASE     0x00600000U /* 2 MB: 0x00600000..0x007FFFFF */
#define OSB_USER_DMA_SIZE     0x00200000U

typedef struct {
    uint64_t tx_pings;
    uint64_t rx_replies;
    uint8_t  mac[6];
    uint8_t  peer_mac[6];
    uint8_t  peer_resolved;
    uint8_t  nic_ready;
    uint8_t  link_up;
    uint8_t  link_fd;
    uint16_t link_speed;
    uint8_t  pad[2];
    uint32_t mmio_base;
    uint32_t nic_ctrl;
    uint32_t nic_status;
    uint16_t rdh;
    uint16_t rdt;
    uint16_t tdh;
    uint16_t tdt;
} driver_stats_t;

#endif /* OSB_SHARED_ABI_H */
