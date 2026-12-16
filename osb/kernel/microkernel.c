#include "../../common/types.h"
#include "../../common/io.h"
#include "../../common/string.h"
#include "../../common/multiboot2.h"
#include "../../common/serial.h"
#include "../../common/display.h"
#include "../../common/pci.h"
#include "../shared_abi.h"

/* =========================================================================
 * GDT / TSS / IDT Structures
 * ========================================================================= */
typedef struct PACKED {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  gran;
    uint8_t  base_high;
} gdt_entry_t;

typedef struct PACKED {
    uint16_t limit;
    uint32_t base;
} gdt_ptr_t;

typedef struct PACKED {
    uint32_t prev_tss;
    uint32_t esp0;
    uint32_t ss0;
    uint32_t esp1, ss1;
    uint32_t esp2, ss2;
    uint32_t cr3, eip, eflags;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs;
    uint32_t ldt;
    uint16_t trap;
    uint16_t iomap_base;
} tss_entry_t;

typedef struct PACKED {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  zero;
    uint8_t  type_attr;
    uint16_t offset_high;
} idt_entry_t;

typedef struct PACKED {
    uint16_t limit;
    uint32_t base;
} idt_ptr_t;

typedef struct {
    uint32_t ds;
    uint32_t edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;
    uint32_t int_no;
    uint32_t err_code;
    uint32_t eip, cs, eflags;
} regs_t;

extern void gdt_flush(uint32_t gdt_ptr);
extern void tss_flush(void);
extern void idt_load(uint32_t idt_ptr);
extern void enter_usermode(uint32_t entry, uint32_t user_esp);
extern void supervisor_return_from_fault(void);

extern void irq0_stub(void);
extern void irq_spurious_master(void);
extern void irq_spurious_slave(void);
extern void syscall_stub(void);

extern void isr0(void);  extern void isr1(void);  extern void isr2(void);  extern void isr3(void);
extern void isr4(void);  extern void isr5(void);  extern void isr6(void);  extern void isr7(void);
extern void isr8(void);  extern void isr9(void);  extern void isr10(void); extern void isr11(void);
extern void isr12(void); extern void isr13(void); extern void isr14(void); extern void isr15(void);
extern void isr16(void); extern void isr17(void); extern void isr18(void); extern void isr19(void);
extern void isr20(void); extern void isr21(void); extern void isr22(void); extern void isr23(void);
extern void isr24(void); extern void isr25(void); extern void isr26(void); extern void isr27(void);
extern void isr28(void); extern void isr29(void); extern void isr30(void); extern void isr31(void);

extern const uint8_t _driver_blob_start[];
extern const uint8_t _driver_blob_end[];

uint32_t g_sup_esp = 0;
uint32_t g_sup_ebp = 0;

static gdt_entry_t g_gdt[6];
static gdt_ptr_t   g_gdt_ptr;
static tss_entry_t g_tss;
static uint8_t     g_kernel_trap_stack[16384] ALIGNED(16);
static idt_entry_t g_idt[256];
static idt_ptr_t   g_idt_ptr;

/* =========================================================================
 * Hardware-Isolated Paging (Ring 0 Supervisor vs Ring 3 User Space)
 * ========================================================================= */
#define PTE_PRESENT (1U << 0)
#define PTE_RW      (1U << 1)
#define PTE_USER    (1U << 2)
#define PTE_PCD     (1U << 4)

static uint32_t g_page_dir[1024]        ALIGNED(4096);
static uint32_t g_page_tables[64][1024] ALIGNED(4096);
static uint32_t g_pt_next = 0;

static void map_page(uint32_t vaddr, uint32_t paddr, uint32_t flags) {
    uint32_t pde_idx = vaddr >> 22;
    uint32_t pte_idx = (vaddr >> 12) & 0x3FFU;
    uint32_t *pt = NULL;

    if (g_page_dir[pde_idx] & PTE_PRESENT) {
        pt = (uint32_t *)(uintptr_t)(g_page_dir[pde_idx] & ~0xFFFU);
        if (flags & PTE_USER) {
            g_page_dir[pde_idx] |= PTE_USER;
        }
    } else {
        if (g_pt_next >= 64U) return;
        pt = g_page_tables[g_pt_next++];
        memset(pt, 0, 4096U);
        g_page_dir[pde_idx] = (uint32_t)(uintptr_t)pt | PTE_PRESENT | PTE_RW | (flags & PTE_USER);
    }
    pt[pte_idx] = (paddr & ~0xFFFU) | (flags | PTE_PRESENT);
}

static void map_range(uint32_t vstart, uint32_t pstart, uint32_t size, uint32_t flags) {
    uint32_t off = vstart & 0xFFFU;
    uint32_t v = vstart & ~0xFFFU;
    uint32_t p = pstart & ~0xFFFU;
    uint32_t total = size + off;
    for (uint32_t done = 0; done < total; done += 4096U) {
        map_page(v + done, p + done, flags);
    }
}

static void paging_init(const mb_fb_info_t *fb, const pci_nic_info_t *nic) {
    memset(g_page_dir, 0, sizeof(g_page_dir));
    g_pt_next = 0;

    /* 0x00000000 .. 0x003FFFFF: Supervisor-only microkernel space (USER=0) */
    map_range(0x00000000U, 0x00000000U, 0x00400000U, PTE_RW);

    /* 0x00400000 .. 0x004FFFFF: User-space driver code/data/BSS/stack (USER=1) */
    map_range(OSB_USER_CODE_BASE, OSB_USER_CODE_BASE, OSB_USER_CODE_SIZE, PTE_RW | PTE_USER);

    /* 0x00580000 .. 0x00580FFF: User-space burst buffer page (USER=1).
     * 0x00581000 is intentionally left UNMAPPED as the Ring-3 guard page. */
    map_range(OSB_USER_BURST_PAGE, OSB_USER_BURST_PAGE, 4096U, PTE_RW | PTE_USER);

    /* 0x00600000 .. 0x007FFFFF: User-space NIC DMA pool (USER=1, PCD=1) */
    map_range(OSB_USER_DMA_BASE, OSB_USER_DMA_BASE, OSB_USER_DMA_SIZE, PTE_RW | PTE_USER | PTE_PCD);

    /* Linear framebuffer: Supervisor-only (USER=0) */
    if (fb && fb->present && fb->phys_addr >= 0x00400000U) {
        uint32_t fb_bytes = fb->pitch * fb->height;
        if (fb_bytes == 0U) fb_bytes = 800U * 600U * 4U;
        map_range(fb->phys_addr, fb->phys_addr, fb_bytes, PTE_RW | PTE_PCD);
    }

    /* NIC MMIO BAR: Granted to Ring-3 driver (USER=1, PCD=1) */
    if (nic && nic->found) {
        uint32_t mmio = pci_find_mmio_bar(nic);
        if (mmio != 0U) {
            map_range(mmio, mmio, 0x00040000U, PTE_RW | PTE_USER | PTE_PCD);
        }
    }

    __asm__ volatile (
        "mov %0, %%cr3\n"
        "mov %%cr0, %%eax\n"
        "orl $0x80000000, %%eax\n"
        "mov %%eax, %%cr0\n"
        : : "r"(g_page_dir) : "eax", "memory"
    );
}

/* =========================================================================
 * GDT / TSS / IDT / PIC / PIT
 * ========================================================================= */
static void gdt_set_gate(int idx, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    g_gdt[idx].base_low  = (uint16_t)(base & 0xFFFFU);
    g_gdt[idx].base_mid  = (uint8_t)((base >> 16) & 0xFFU);
    g_gdt[idx].base_high = (uint8_t)((base >> 24) & 0xFFU);
    g_gdt[idx].limit_low = (uint16_t)(limit & 0xFFFFU);
    g_gdt[idx].gran      = (uint8_t)(((limit >> 16) & 0x0FU) | (gran & 0xF0U));
    g_gdt[idx].access    = access;
}

static void idt_set_gate(uint8_t num, uint32_t handler, uint16_t sel, uint8_t flags) {
    g_idt[num].offset_low  = (uint16_t)(handler & 0xFFFFU);
    g_idt[num].selector    = sel;
    g_idt[num].zero        = 0;
    g_idt[num].type_attr   = flags;
    g_idt[num].offset_high = (uint16_t)((handler >> 16) & 0xFFFFU);
}

static void pic_remap_irq0_only(void) {
    outb(0x20, 0x11); io_wait();
    outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait();
    outb(0xA1, 0x28); io_wait();
    outb(0x21, 0x04); io_wait();
    outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait();
    outb(0xA1, 0x01); io_wait();
    outb(0x21, 0xFE); /* Unmask IRQ0 only */
    outb(0xA1, 0xFF);
}

static void pit_init_1000hz(void) {
    uint32_t div = 1193182U / 1000U;
    outb(0x43, 0x36);
    outb(0x40, (uint8_t)(div & 0xFFU));
    outb(0x40, (uint8_t)((div >> 8) & 0xFFU));
}

/* =========================================================================
 * Microkernel State & Accurate Statistics
 * ========================================================================= */
static volatile uint64_t g_ticks_ms = 0;

static inline uint64_t read_ticks_ms(void) {
    uint32_t hi1, lo, hi2;
    do {
        hi1 = (uint32_t)(g_ticks_ms >> 32);
        lo  = (uint32_t)g_ticks_ms;
        hi2 = (uint32_t)(g_ticks_ms >> 32);
    } while (hi1 != hi2);
    return ((uint64_t)hi1 << 32) | (uint64_t)lo;
}

static bool              g_ui_ready = false;

static pci_nic_info_t    g_pci;
static uint16_t          g_nic_io_base = 0;

static uint64_t          g_base_tx = 0;
static uint64_t          g_base_rx = 0;
static uint64_t          g_total_tx = 0;
static uint64_t          g_total_rx = 0;
static uint64_t          g_last_reply_ms = 0;

static uint64_t          g_prev_rate_ms = 0;
static uint64_t          g_prev_rate_tx = 0;
static uint64_t          g_prev_rate_rx = 0;
static uint32_t          g_tx_rate_pps  = 0;
static uint32_t          g_rx_rate_pps  = 0;

static uint64_t          g_last_ui_ms     = 0;
static uint64_t          g_last_serial_ms = 0;

static uint8_t           g_drv_mac[6];
static uint8_t           g_peer_mac[6];
static bool              g_drv_mac_known = false;
static bool              g_peer_resolved = false;
static bool              g_link_up       = false;
static bool              g_link_fd       = false;
static uint16_t          g_link_speed    = 0;

static uint32_t          g_driver_gen      = 1;
static uint32_t          g_driver_restarts = 0;
static bool              g_driver_running  = false;

static uint32_t          g_last_fault_vec = 0;
static uint32_t          g_last_fault_eip = 0;
static uint32_t          g_last_fault_cr2 = 0;
static uint32_t          g_last_fault_err = 0;
static uint64_t          g_last_fault_ms  = 0;

static uint32_t          g_dbg_mmio_base  = 0;
static uint32_t          g_dbg_nic_ctrl   = 0;
static uint32_t          g_dbg_nic_status = 0;
static uint16_t          g_dbg_rdh        = 0;
static uint16_t          g_dbg_rdt        = 0;
static uint16_t          g_dbg_tdh        = 0;
static uint16_t          g_dbg_tdt        = 0;

static const char *exc_name(uint32_t vec) {
    static const char *const names[32] = {
        "#DE Divide Error", "#DB Debug", "NMI", "#BP Breakpoint",
        "#OF Overflow", "#BR Bound Range", "#UD Invalid Opcode", "#NM Device N/A",
        "#DF Double Fault", "Coprocessor Overrun", "#TS Invalid TSS", "#NP Seg Not Present",
        "#SS Stack Fault", "#GP General Protection", "#PF Page Fault", "Reserved",
        "#MF x87 FP", "#AC Alignment Check", "#MC Machine Check", "#XM SIMD FP",
        "#VE Virtualization", "#CP Control Protection", "Reserved", "Reserved",
        "Reserved", "Reserved", "Reserved", "Reserved",
        "#HV Hypervisor", "#VC VMM Comm", "#SX Security", "Reserved"
    };
    return (vec < 32U) ? names[vec] : "Unknown Exception";
}

static void format_uptime(uint64_t ms, char *out, size_t sz) {
    uint32_t rem_ms = 0;
    uint64_t total_sec = udiv64_32(ms, 1000U, &rem_ms);
    uint32_t sec = 0;
    uint64_t total_min = udiv64_32(total_sec, 60U, &sec);
    uint32_t min = 0;
    uint64_t hrs = udiv64_32(total_min, 60U, &min);
    snprintf(out, sz, "%02llu:%02u:%02u.%03u", hrs, min, sec, rem_ms);
}

static void draw_dashboard_static(void) {
    display_clear(DISP_BLACK);
    display_fill_row(0, ' ', DISP_WHITE, DISP_GREEN);
    display_puts_at(2, 0, "OSB - MICROKERNEL  |  Network Driver Privilege: RING 3 (USER SPACE)", DISP_WHITE, DISP_GREEN);
    display_hline(1, DISP_DARK_GRAY, DISP_BLACK);

    display_puts_at(2, 2, "IP Address : 192.168.0.2   Netmask: 255.255.255.0   Target: 192.168.0.1", DISP_LIGHT_CYAN, DISP_BLACK);
    display_printf_at(2, 3, DISP_WHITE, DISP_BLACK,
                      "NIC Device : %s (PCI %04x:%04x)",
                      g_pci.name, g_pci.vendor_id, g_pci.device_id);
    display_hline(7, DISP_DARK_GRAY, DISP_BLACK);
    display_puts_at(2, 21, "Isolation : Hardware Paging (USER=0 kernel) + TSS Ring-3 fault trap", DISP_LIGHT_GRAY, DISP_BLACK);
    display_puts_at(2, 22, "Recovery  : Driver crashes restart cleanly from pristine kernel image", DISP_LIGHT_GRAY, DISP_BLACK);
}

static void update_dashboard(void) {
    if (!g_ui_ready) return;

    uint64_t now = read_ticks_ms();
    uint64_t since_reply = (g_total_rx > 0ULL) ? (now - g_last_reply_ms) : now;
    char up_str[32];
    format_uptime(now, up_str, sizeof(up_str));

    if (g_drv_mac_known) {
        display_printf_at(2, 4, DISP_WHITE, DISP_BLACK,
                          "Local MAC  : %02x:%02x:%02x:%02x:%02x:%02x   (Driver in CPL=3, IOPL=0)     ",
                          g_drv_mac[0], g_drv_mac[1], g_drv_mac[2],
                          g_drv_mac[3], g_drv_mac[4], g_drv_mac[5]);
    } else {
        display_puts_at(2, 4, "Local MAC  : Initializing Ring-3 driver...                          ", DISP_YELLOW, DISP_BLACK);
    }

    if (g_link_up) {
        display_printf_at(2, 5, DISP_LIGHT_GREEN, DISP_BLACK,
                          "Link       : UP (%u Mbps %s)                                    ",
                          (uint32_t)g_link_speed, g_link_fd ? "Full-Duplex" : "Half-Duplex");
    } else {
        display_puts_at(2, 5, "Link       : DOWN (check Ethernet cable / PHY)                      ", DISP_LIGHT_RED, DISP_BLACK);
    }

    if (g_peer_resolved) {
        display_printf_at(2, 6, DISP_LIGHT_GREEN, DISP_BLACK,
                          "Peer OSA   : ARP RESOLVED (%02x:%02x:%02x:%02x:%02x:%02x)               ",
                          g_peer_mac[0], g_peer_mac[1], g_peer_mac[2],
                          g_peer_mac[3], g_peer_mac[4], g_peer_mac[5]);
    } else {
        display_puts_at(2, 6, "Peer OSA   : Resolving 192.168.0.1 via ARP...                       ", DISP_YELLOW, DISP_BLACK);
    }

    uint8_t reply_col = (since_reply > 1000ULL && g_total_rx > 0ULL) ? DISP_LIGHT_RED : DISP_YELLOW;
    display_printf_at(2, 9,  DISP_WHITE,       DISP_BLACK, "Time Since Boot            : %-24s", up_str);
    display_printf_at(2, 10, reply_col,        DISP_BLACK, "Elapsed Since Last Reply   : %-10llu ms           ", since_reply);
    display_printf_at(2, 11, DISP_LIGHT_GREEN, DISP_BLACK, "Total Handled Messages     : %-14llu (ICMP replies RX)", g_total_rx);
    display_printf_at(2, 12, DISP_WHITE,       DISP_BLACK, "Total Pings Sent (TX)      : %-14llu              ", g_total_tx);
    display_printf_at(2, 13, DISP_LIGHT_CYAN,  DISP_BLACK, "Transmission Frequency     : TX %6u pkt/s  |  RX %6u pkt/s  ", g_tx_rate_pps, g_rx_rate_pps);

    if (g_driver_running) {
        display_printf_at(2, 15, DISP_LIGHT_GREEN, DISP_BLACK,
                          "Driver State               : RUNNING (Ring 3, Generation #%u)      ", g_driver_gen);
    } else {
        display_printf_at(2, 15, DISP_YELLOW, DISP_BLACK,
                          "Driver State               : RESTARTING USER DRIVER...            ");
    }
    display_printf_at(2, 16, (g_driver_restarts > 0U) ? DISP_YELLOW : DISP_WHITE, DISP_BLACK,
                      "Driver Restarts            : %-6u                               ", g_driver_restarts);

    if (g_driver_restarts > 0U) {
        display_printf_at(2, 17, DISP_LIGHT_RED, DISP_BLACK,
                          "Last User Fault            : %s EIP=0x%08x CR2=0x%08x @ %llu ms",
                          exc_name(g_last_fault_vec), g_last_fault_eip, g_last_fault_cr2, g_last_fault_ms);
    } else {
        display_puts_at(2, 17, "Last User Fault            : None                                 ", DISP_DARK_GRAY, DISP_BLACK);
    }

    display_printf_at(2, 19, DISP_DARK_GRAY, DISP_BLACK,
                      "HW Debug   : BAR=%08x CTRL=%08x STAT=%08x T=%02u/%02u R=%02u/%02u ",
                      g_dbg_mmio_base, g_dbg_nic_ctrl, g_dbg_nic_status,
                      (uint32_t)g_dbg_tdh, (uint32_t)g_dbg_tdt,
                      (uint32_t)g_dbg_rdh, (uint32_t)g_dbg_rdt);
}

/* =========================================================================
 * Syscall Dispatcher (int 0x80)
 * ========================================================================= */
static bool validate_user_ptr(uint32_t ptr, uint32_t size) {
    if (size == 0U || ptr + size < ptr) return false;
    if (ptr >= OSB_USER_CODE_BASE && ptr + size <= OSB_USER_CODE_BASE + OSB_USER_CODE_SIZE) {
        return true;
    }
    if (ptr >= OSB_USER_DMA_BASE && ptr + size <= OSB_USER_DMA_BASE + OSB_USER_DMA_SIZE) {
        return true;
    }
    return false;
}

static bool validate_io_port(uint16_t port, uint32_t width) {
    if (g_nic_io_base == 0U) return false;
    if (width != 1U && width != 2U && width != 4U) return false;
    if (port < g_nic_io_base || (uint32_t)port + width > (uint32_t)g_nic_io_base + 0x100U) {
        return false;
    }
    return true;
}

static void osb_syscall_handler(regs_t *r) {
    uint32_t num = r->eax;
    uint32_t a1  = r->ebx;
    uint32_t a2  = r->ecx;
    uint32_t a3  = r->edx;

    switch (num) {
    case SYS_GET_TICKS_MS:
        r->eax = (uint32_t)g_ticks_ms;
        break;

    case SYS_GET_NIC_INFO:
        if (!validate_user_ptr(a1, sizeof(pci_nic_info_t))) {
            r->eax = (uint32_t)-1;
            break;
        }
        memcpy((void *)(uintptr_t)a1, &g_pci, sizeof(pci_nic_info_t));
        r->eax = 0U;
        break;

    case SYS_IO_IN: {
        uint16_t port = (uint16_t)(a1 & 0xFFFFU);
        if (!validate_io_port(port, a2)) {
            r->eax = 0xFFFFFFFFU;
            break;
        }
        if (a2 == 1U)      r->eax = (uint32_t)inb(port);
        else if (a2 == 2U) r->eax = (uint32_t)inw(port);
        else               r->eax = inl(port);
        break;
    }

    case SYS_IO_OUT: {
        uint16_t port = (uint16_t)(a1 & 0xFFFFU);
        if (!validate_io_port(port, a2)) {
            r->eax = (uint32_t)-1;
            break;
        }
        if (a2 == 1U)      outb(port, (uint8_t)(a3 & 0xFFU));
        else if (a2 == 2U) outw(port, (uint16_t)(a3 & 0xFFFFU));
        else               outl(port, a3);
        r->eax = 0U;
        break;
    }

    case SYS_REPORT_STATS: {
        if (!validate_user_ptr(a1, sizeof(driver_stats_t))) {
            r->eax = (uint32_t)-1;
            break;
        }
        driver_stats_t st;
        memcpy(&st, (const void *)(uintptr_t)a1, sizeof(driver_stats_t));
        g_total_tx = g_base_tx + st.tx_pings;
        uint64_t new_rx = g_base_rx + st.rx_replies;
        if (new_rx > g_total_rx) {
            g_total_rx = new_rx;
            g_last_reply_ms = g_ticks_ms;
        }
        if (st.nic_ready) {
            memcpy(g_drv_mac, st.mac, 6);
            g_drv_mac_known = true;
        }
        g_link_up    = (st.link_up != 0U);
        g_link_fd    = (st.link_fd != 0U);
        g_link_speed = st.link_speed;
        if (st.peer_resolved) {
            memcpy(g_peer_mac, st.peer_mac, 6);
            g_peer_resolved = true;
        }
        g_dbg_mmio_base  = st.mmio_base;
        g_dbg_nic_ctrl   = st.nic_ctrl;
        g_dbg_nic_status = st.nic_status;
        g_dbg_rdh        = st.rdh;
        g_dbg_rdt        = st.rdt;
        g_dbg_tdh        = st.tdh;
        g_dbg_tdt        = st.tdt;
        r->eax = 0U;
        break;
    }

    case SYS_PCI_BUSMASTER:
        if (g_pci.found) {
            pci_enable_busmaster(&g_pci);
        }
        r->eax = 0U;
        break;

    case SYS_LOG:
        if (validate_user_ptr(a1, 1U)) {
            const char *msg = (const char *)(uintptr_t)a1;
            for (uint32_t i = 0; i < 200U && validate_user_ptr(a1 + i, 1U); i++) {
                if (msg[i] == '\0') break;
                serial_putc(msg[i]);
            }
        }
        r->eax = 0U;
        break;

    case SYS_SLEEP_MS: {
        uint64_t target = read_ticks_ms() + (uint64_t)a1;
        sti();
        while (read_ticks_ms() < target) {
            hlt();
        }
        cli();
        r->eax = 0U;
        break;
    }

    default:
        r->eax = (uint32_t)-1;
        break;
    }
}

/* =========================================================================
 * Interrupt & Fault Handler
 * ========================================================================= */
void osb_isr_handler(regs_t *r) {
    if (r->int_no == 32U) {
        g_ticks_ms = g_ticks_ms + 1ULL;
        uint64_t now = g_ticks_ms;

        if (now - g_prev_rate_ms >= 1000ULL) {
            uint32_t elapsed = (uint32_t)(now - g_prev_rate_ms);
            uint64_t dtx = g_total_tx - g_prev_rate_tx;
            uint64_t drx = g_total_rx - g_prev_rate_rx;
            g_prev_rate_tx = g_total_tx;
            g_prev_rate_rx = g_total_rx;
            g_prev_rate_ms = now;
            if (elapsed > 0U) {
                uint32_t rem;
                g_tx_rate_pps = (uint32_t)udiv64_32(dtx * 1000ULL, elapsed, &rem);
                g_rx_rate_pps = (uint32_t)udiv64_32(drx * 1000ULL, elapsed, &rem);
            }
        }

        if (g_ui_ready && (now - g_last_ui_ms >= 100ULL)) {
            g_last_ui_ms = now;
            update_dashboard();
        }

        if (g_ui_ready && (now - g_last_serial_ms >= 500ULL)) {
            g_last_serial_ms = now;
            uint64_t since_reply = (g_total_rx > 0ULL) ? (now - g_last_reply_ms) : now;
            serial_printf("[OSB] up_ms=%llu since_reply_ms=%llu tx=%llu rx=%llu "
                          "tx_pps=%u rx_pps=%u restarts=%u gen=%u link=%u(%uM) t=%u/%u r=%u/%u\n",
                          now, since_reply, g_total_tx, g_total_rx,
                          g_tx_rate_pps, g_rx_rate_pps, g_driver_restarts, g_driver_gen,
                          (uint32_t)g_link_up, (uint32_t)g_link_speed,
                          (uint32_t)g_dbg_tdh, (uint32_t)g_dbg_tdt,
                          (uint32_t)g_dbg_rdh, (uint32_t)g_dbg_rdt);
        }

        outb(0x20, 0x20);
        return;
    }

    if (r->int_no == 0x80U) {
        osb_syscall_handler(r);
        return;
    }

    /* Ring-3 User Driver Fault: Isolate & Return to Microkernel Recovery Loop */
    if ((r->cs & 3U) == 3U) {
        g_last_fault_vec = r->int_no;
        g_last_fault_eip = r->eip;
        g_last_fault_cr2 = read_cr2();
        g_last_fault_err = r->err_code;
        g_last_fault_ms  = g_ticks_ms;
        supervisor_return_from_fault();
    }

    /* Ring-0 Microkernel Fatal Fault (should never happen) */
    cli();
    uint32_t cr2 = read_cr2();
    serial_printf("[OSB] MICROKERNEL PANIC vec=%u (%s) eip=0x%08x cr2=0x%08x err=0x%x\n",
                  r->int_no, exc_name(r->int_no), r->eip, cr2, r->err_code);
    display_clear(DISP_RED);
    display_printf_at(2, 2, DISP_WHITE, DISP_RED,
                      "OSB MICROKERNEL PANIC vec=%u (%s) eip=0x%08x cr2=0x%08x",
                      r->int_no, exc_name(r->int_no), r->eip, cr2);
    for (;;) {
        cli();
        hlt();
    }
}

static void gdt_and_tss_init(void) {
    memset(&g_tss, 0, sizeof(g_tss));
    g_tss.ss0        = 0x10U;
    g_tss.esp0       = (uint32_t)(uintptr_t)(g_kernel_trap_stack + sizeof(g_kernel_trap_stack));
    g_tss.iomap_base = sizeof(g_tss);

    gdt_set_gate(0, 0, 0, 0, 0);
    gdt_set_gate(1, 0, 0xFFFFFFFFU, 0x9AU, 0xCFU); /* 0x08 Kernel CS */
    gdt_set_gate(2, 0, 0xFFFFFFFFU, 0x92U, 0xCFU); /* 0x10 Kernel DS */
    gdt_set_gate(3, 0, 0xFFFFFFFFU, 0xFAU, 0xCFU); /* 0x18 User CS (DPL=3) */
    gdt_set_gate(4, 0, 0xFFFFFFFFU, 0xF2U, 0xCFU); /* 0x20 User DS (DPL=3) */
    gdt_set_gate(5, (uint32_t)(uintptr_t)&g_tss, sizeof(g_tss) - 1U, 0x89U, 0x00U); /* 0x28 TSS */

    g_gdt_ptr.limit = sizeof(g_gdt) - 1U;
    g_gdt_ptr.base  = (uint32_t)(uintptr_t)g_gdt;
    gdt_flush((uint32_t)(uintptr_t)&g_gdt_ptr);
    tss_flush();
}

static void idt_init(void) {
    memset(g_idt, 0, sizeof(g_idt));
    idt_set_gate(0,  (uint32_t)(uintptr_t)isr0,  0x08, 0x8E);
    idt_set_gate(1,  (uint32_t)(uintptr_t)isr1,  0x08, 0x8E);
    idt_set_gate(2,  (uint32_t)(uintptr_t)isr2,  0x08, 0x8E);
    idt_set_gate(3,  (uint32_t)(uintptr_t)isr3,  0x08, 0x8E);
    idt_set_gate(4,  (uint32_t)(uintptr_t)isr4,  0x08, 0x8E);
    idt_set_gate(5,  (uint32_t)(uintptr_t)isr5,  0x08, 0x8E);
    idt_set_gate(6,  (uint32_t)(uintptr_t)isr6,  0x08, 0x8E);
    idt_set_gate(7,  (uint32_t)(uintptr_t)isr7,  0x08, 0x8E);
    idt_set_gate(8,  (uint32_t)(uintptr_t)isr8,  0x08, 0x8E);
    idt_set_gate(9,  (uint32_t)(uintptr_t)isr9,  0x08, 0x8E);
    idt_set_gate(10, (uint32_t)(uintptr_t)isr10, 0x08, 0x8E);
    idt_set_gate(11, (uint32_t)(uintptr_t)isr11, 0x08, 0x8E);
    idt_set_gate(12, (uint32_t)(uintptr_t)isr12, 0x08, 0x8E);
    idt_set_gate(13, (uint32_t)(uintptr_t)isr13, 0x08, 0x8E);
    idt_set_gate(14, (uint32_t)(uintptr_t)isr14, 0x08, 0x8E);
    idt_set_gate(15, (uint32_t)(uintptr_t)isr15, 0x08, 0x8E);
    idt_set_gate(16, (uint32_t)(uintptr_t)isr16, 0x08, 0x8E);
    idt_set_gate(17, (uint32_t)(uintptr_t)isr17, 0x08, 0x8E);
    idt_set_gate(18, (uint32_t)(uintptr_t)isr18, 0x08, 0x8E);
    idt_set_gate(19, (uint32_t)(uintptr_t)isr19, 0x08, 0x8E);
    idt_set_gate(20, (uint32_t)(uintptr_t)isr20, 0x08, 0x8E);
    idt_set_gate(21, (uint32_t)(uintptr_t)isr21, 0x08, 0x8E);
    idt_set_gate(22, (uint32_t)(uintptr_t)isr22, 0x08, 0x8E);
    idt_set_gate(23, (uint32_t)(uintptr_t)isr23, 0x08, 0x8E);
    idt_set_gate(24, (uint32_t)(uintptr_t)isr24, 0x08, 0x8E);
    idt_set_gate(25, (uint32_t)(uintptr_t)isr25, 0x08, 0x8E);
    idt_set_gate(26, (uint32_t)(uintptr_t)isr26, 0x08, 0x8E);
    idt_set_gate(27, (uint32_t)(uintptr_t)isr27, 0x08, 0x8E);
    idt_set_gate(28, (uint32_t)(uintptr_t)isr28, 0x08, 0x8E);
    idt_set_gate(29, (uint32_t)(uintptr_t)isr29, 0x08, 0x8E);
    idt_set_gate(30, (uint32_t)(uintptr_t)isr30, 0x08, 0x8E);
    idt_set_gate(31, (uint32_t)(uintptr_t)isr31, 0x08, 0x8E);
    idt_set_gate(32, (uint32_t)(uintptr_t)irq0_stub, 0x08, 0x8E);
    for (uint8_t v = 33U; v <= 39U; v++) {
        idt_set_gate(v, (uint32_t)(uintptr_t)irq_spurious_master, 0x08, 0x8E);
    }
    for (uint8_t v = 40U; v <= 47U; v++) {
        idt_set_gate(v, (uint32_t)(uintptr_t)irq_spurious_slave, 0x08, 0x8E);
    }

    /* Syscall gate 0x80: DPL=3 (0xEE) so Ring-3 driver can invoke it */
    idt_set_gate(0x80, (uint32_t)(uintptr_t)syscall_stub, 0x08, 0xEE);

    g_idt_ptr.limit = sizeof(g_idt) - 1U;
    g_idt_ptr.base  = (uint32_t)(uintptr_t)g_idt;
    idt_load((uint32_t)(uintptr_t)&g_idt_ptr);
}

static void load_user_driver_image(void) {
    uint32_t blob_sz = (uint32_t)(uintptr_t)(_driver_blob_end - _driver_blob_start);
    if (blob_sz > OSB_USER_CODE_SIZE - 4096U) {
        blob_sz = OSB_USER_CODE_SIZE - 4096U;
    }
    memset((void *)(uintptr_t)OSB_USER_CODE_BASE, 0, OSB_USER_CODE_SIZE);
    memset((void *)(uintptr_t)OSB_USER_BURST_PAGE, 0, 4096U);
    memcpy((void *)(uintptr_t)OSB_USER_CODE_BASE, _driver_blob_start, blob_sz);
}

static void sleep_ms_ring0(uint32_t ms) {
    uint64_t target = read_ticks_ms() + (uint64_t)ms;
    while (read_ticks_ms() < target) {
        hlt();
    }
}

void osb_main(uint32_t mb_magic, uint32_t mb_info_addr) {
    serial_init();
    serial_puts("[OSB] Booting Microkernel...\n");

    mb_fb_info_t fb;
    mb2_parse_framebuffer(mb_magic, mb_info_addr, &fb);

    gdt_and_tss_init();
    idt_init();
    pic_remap_irq0_only();
    pit_init_1000hz();

    pci_find_nic(&g_pci);
    if (g_pci.found) {
        for (int i = 0; i < 6; i++) {
            if (g_pci.bar[i] & 1U) {
                g_nic_io_base = (uint16_t)(g_pci.bar[i] & ~0x3U);
                break;
            }
        }
    }

    paging_init(&fb, &g_pci);
    memset((void *)(uintptr_t)OSB_USER_DMA_BASE, 0, OSB_USER_DMA_SIZE);
    display_init(&fb);
    draw_dashboard_static();
    g_ui_ready = true;
    update_dashboard();

    sti();

    serial_printf("[OSB] NIC=%s vid=%04x did=%04x io=0x%04x\n",
                  g_pci.name, g_pci.vendor_id, g_pci.device_id, g_nic_io_base);

    for (;;) {
        load_user_driver_image();
        g_driver_running = true;
        cli();
        update_dashboard();
        sti();

        /* Transfers control to CPL=3; returns only if user driver faults! */
        enter_usermode(OSB_USER_CODE_BASE, OSB_USER_STACK_TOP);

        /* Ring-3 driver crashed! Commit stats, display restart, reload & resume */
        g_driver_running = false;
        g_link_up = false;
        g_base_tx = g_total_tx;
        g_base_rx = g_total_rx;
        g_driver_restarts++;

        serial_printf("[OSB] USER DRIVER FAULT #%u vec=%u (%s) eip=0x%08x cr2=0x%08x -> RESTARTING\n",
                      g_driver_restarts, g_last_fault_vec, exc_name(g_last_fault_vec),
                      g_last_fault_eip, g_last_fault_cr2);

        cli();
        update_dashboard();
        sti();
        sleep_ms_ring0(200U);
        g_driver_gen++;
    }
}
