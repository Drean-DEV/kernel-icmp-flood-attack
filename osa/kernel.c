#include "../common/types.h"
#include "../common/io.h"
#include "../common/string.h"
#include "../common/multiboot2.h"
#include "../common/serial.h"
#include "../common/display.h"
#include "../common/pci.h"
#include "../common/nic.h"
#include "../common/net_proto.h"

/* =========================================================================
 * Configuration Constants
 * ========================================================================= */
#define OSA_IP               IP4_ADDR(192, 168, 0, 1)
#define OSB_IP               IP4_ADDR(192, 168, 0, 2)
#define OSA_NETMASK_STR      "255.255.255.0"

#define OSA_DMA_BASE         0x00400000U
#define OSA_META_BASE        0x00800000U /* 4 MB: 0x00800000..0x00BFFFFF for queue & free stack */
#define OSA_ARENA_BASE       0x01000000U
#define OSA_SLOT_SIZE        128U
#define OSA_ARENA_SLOTS      262144U /* 32 MB: 0x01000000..0x02FFFFFF; 0x03000000 is UNMAPPED guard */
#define OSA_QUEUE_CAP        (OSA_ARENA_SLOTS + 64U)

#define OSA_PACE_INTERVAL_MS 2U      /* Process 1 request every 2 ms (500 pkt/s pace) */
#define OSA_BURST_SIZE       36U     /* Counter-attack burst size to overwhelm OSB */
#define OSA_BURST_FLUSH_MS   100U    /* Max wait before flushing partial burst */

/* =========================================================================
 * GDT / IDT / Interrupt Structures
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
extern void idt_load(uint32_t idt_ptr);
extern void irq0_stub(void);
extern void irq_spurious_master(void);
extern void irq_spurious_slave(void);

extern void isr0(void);  extern void isr1(void);  extern void isr2(void);  extern void isr3(void);
extern void isr4(void);  extern void isr5(void);  extern void isr6(void);  extern void isr7(void);
extern void isr8(void);  extern void isr9(void);  extern void isr10(void); extern void isr11(void);
extern void isr12(void); extern void isr13(void); extern void isr14(void); extern void isr15(void);
extern void isr16(void); extern void isr17(void); extern void isr18(void); extern void isr19(void);
extern void isr20(void); extern void isr21(void); extern void isr22(void); extern void isr23(void);
extern void isr24(void); extern void isr25(void); extern void isr26(void); extern void isr27(void);
extern void isr28(void); extern void isr29(void); extern void isr30(void); extern void isr31(void);

static gdt_entry_t g_gdt[3];
static gdt_ptr_t   g_gdt_ptr;
static idt_entry_t g_idt[256];
static idt_ptr_t   g_idt_ptr;

/* =========================================================================
 * Paging Structures (4 KB pages)
 * ========================================================================= */
#define PTE_PRESENT (1U << 0)
#define PTE_RW      (1U << 1)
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
    } else {
        if (g_pt_next >= 64U) return;
        pt = g_page_tables[g_pt_next++];
        memset(pt, 0, 4096U);
        g_page_dir[pde_idx] = (uint32_t)(uintptr_t)pt | PTE_PRESENT | PTE_RW;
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

    /* Identity map kernel + stacks (0x00000000 .. 0x003FFFFF) */
    map_range(0x00000000U, 0x00000000U, 0x00400000U, PTE_RW);

    /* Identity map Ring-0 NIC DMA region (0x00400000 .. 0x005FFFFF, cache-disabled) */
    map_range(OSA_DMA_BASE, OSA_DMA_BASE, 0x00200000U, PTE_RW | PTE_PCD);

    /* Identity map Kernel RX metadata arena (0x00800000 .. 0x00BFFFFF) */
    map_range(OSA_META_BASE, OSA_META_BASE, 0x00400000U, PTE_RW);

    /* Map Multiboot2 linear framebuffer if outside first 4 MB */
    if (fb && fb->present && fb->phys_addr >= 0x00400000U) {
        uint32_t fb_bytes = fb->pitch * fb->height;
        if (fb_bytes == 0U) fb_bytes = 800U * 600U * 4U;
        map_range(fb->phys_addr, fb->phys_addr, fb_bytes, PTE_RW | PTE_PCD);
    }

    /* Map NIC MMIO BAR if memory-mapped */
    if (nic && nic->found) {
        uint32_t mmio = pci_find_mmio_bar(nic);
        if (mmio != 0U) {
            map_range(mmio, mmio, 0x00040000U, PTE_RW | PTE_PCD);
        }
    }

    /* Map Kernel RX Packet Slab Arena (0x01000000 .. 0x02FFFFFF).
     * Note: 0x03000000 is intentionally left UNMAPPED as the hardware guard page. */
    map_range(OSA_ARENA_BASE, OSA_ARENA_BASE, OSA_ARENA_SLOTS * OSA_SLOT_SIZE, PTE_RW);

    __asm__ volatile (
        "mov %0, %%cr3\n"
        "mov %%cr0, %%eax\n"
        "orl $0x80000000, %%eax\n"
        "mov %%eax, %%cr0\n"
        : : "r"(g_page_dir) : "eax", "memory"
    );
}

/* =========================================================================
 * GDT / IDT / PIC / PIT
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
    outb(0x21, 0x20); io_wait(); /* Master PIC vector 32 */
    outb(0xA1, 0x28); io_wait(); /* Slave PIC vector 40 */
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

void os_sleep_ms(uint32_t ms) {
    uint64_t target = read_ticks_ms() + (uint64_t)ms;
    while (read_ticks_ms() < target) {
        hlt();
    }
}

/* =========================================================================
 * Monolithic Network Driver State & Non-Dropping Slab Queue
 * ========================================================================= */
typedef struct {
    uint16_t id;
    uint16_t seq;
    uint16_t payload_len;
    uint32_t src_ip;
    uint8_t  src_mac[6];
    uint8_t  payload[96];
} queued_icmp_t;

_Static_assert(sizeof(queued_icmp_t) <= OSA_SLOT_SIZE, "queued_icmp_t exceeds OSA_SLOT_SIZE");

static uint32_t *const g_rx_queue   = (uint32_t *)(uintptr_t)OSA_META_BASE;
static uint32_t *const g_free_stack = (uint32_t *)(uintptr_t)(OSA_META_BASE + 0x00180000U);
static uint32_t g_q_head = 0;
static uint32_t g_q_tail = 0;
static uint32_t g_q_count = 0;

static uint32_t g_free_top = 0;
static uint32_t g_arena_bump = 0;

/* Counter-attack burst buffer */
static uint8_t  g_burst_frames[OSA_BURST_SIZE][160];
static uint32_t g_burst_lens[OSA_BURST_SIZE];
static uint32_t g_burst_count = 0;
static uint64_t g_burst_first_ms = 0;

/* Statistics (strictly accurate, no Byzantine reporting) */
static pci_nic_info_t g_pci;
static nic_dev_t      g_nic;
static bool           g_peer_resolved = false;
static uint8_t        g_peer_mac[6];

static uint64_t       g_rx_packets = 0;
static uint64_t       g_handled_msgs = 0;
static uint64_t       g_last_reply_ms = 0;
static uint32_t       g_rx_rate_pps = 0;
static uint32_t       g_tx_rate_pps = 0;

static uint32_t rx_slab_alloc(uint32_t *slot_idx_out) {
    uint32_t idx;
    if (g_free_top > 0U) {
        idx = g_free_stack[--g_free_top];
    } else {
        /* Advances monotonically past OSA_ARENA_SLOTS into 0x03000000 guard page */
        idx = g_arena_bump++;
    }
    *slot_idx_out = idx;
    return OSA_ARENA_BASE + idx * OSA_SLOT_SIZE;
}

static void rx_slab_free(uint32_t idx) {
    if (g_free_top < OSA_ARENA_SLOTS) {
        g_free_stack[g_free_top++] = idx;
    }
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

/* =========================================================================
 * CPU Exception & IRQ0 Handler (Ring-0 Monolithic Kernel Panic on Fault)
 * ========================================================================= */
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

void osa_isr_handler(regs_t *r) {
    if (r->int_no == 32U) {
        g_ticks_ms = g_ticks_ms + 1ULL;
        outb(0x20, 0x20);
        return;
    }

    /* Any CPU exception in Ring 0 crashes the entire monolithic kernel! */
    cli();
    uint32_t cr2 = read_cr2();
    uint64_t now = g_ticks_ms;
    uint64_t since_reply = (g_handled_msgs > 0ULL) ? (now - g_last_reply_ms) : now;
    char up_str[32];
    format_uptime(now, up_str, sizeof(up_str));

    serial_printf("[OSA] KERNEL PANIC vec=%u (%s) eip=0x%08x cr2=0x%08x err=0x%x "
                  "uptime_ms=%llu since_reply_ms=%llu handled=%llu rx=%llu queued=%u\n",
                  r->int_no, exc_name(r->int_no), r->eip, cr2, r->err_code,
                  now, since_reply, g_handled_msgs, g_rx_packets, g_q_count);

    display_clear(DISP_RED);
    display_fill_row(1, ' ', DISP_WHITE, DISP_RED);
    display_puts_at(2, 1, "============================================================================", DISP_YELLOW, DISP_RED);
    display_puts_at(2, 2, "  OSA - UNRECOVERABLE MONOLITHIC KERNEL PANIC (RING 0 DRIVER CRASH)       ", DISP_WHITE, DISP_RED);
    display_puts_at(2, 3, "============================================================================", DISP_YELLOW, DISP_RED);

    display_puts_at(4, 5, "Cause: Network driver exhausted kernel RX memory arena & hit guard page.", DISP_WHITE, DISP_RED);
    display_puts_at(4, 6, "Because the driver executes inside Ring 0, the entire kernel has halted.", DISP_LIGHT_GRAY, DISP_RED);

    display_printf_at(4, 8,  DISP_YELLOW, DISP_RED, "Exception   : vec=%u (%s)", r->int_no, exc_name(r->int_no));
    display_printf_at(4, 9,  DISP_WHITE,  DISP_RED, "Fault EIP   : 0x%08x   CR2: 0x%08x   ERR: 0x%08x", r->eip, cr2, r->err_code);

    display_printf_at(4, 11, DISP_WHITE,  DISP_RED, "Time Since Boot       : %s (%llu ms)", up_str, now);
    display_printf_at(4, 12, DISP_WHITE,  DISP_RED, "Since Last Reply      : %llu ms", since_reply);
    display_printf_at(4, 13, DISP_WHITE,  DISP_RED, "Total Handled Replies : %llu", g_handled_msgs);
    display_printf_at(4, 14, DISP_WHITE,  DISP_RED, "Total RX Requests     : %llu", g_rx_packets);
    display_printf_at(4, 15, DISP_WHITE,  DISP_RED, "RX Queue At Crash     : %u / %u slots", g_q_count, OSA_ARENA_SLOTS);
    display_printf_at(4, 16, DISP_WHITE,  DISP_RED, "Last Measured Rates   : RX %u pkt/s | TX %u pkt/s", g_rx_rate_pps, g_tx_rate_pps);

    display_puts_at(4, 19, "SYSTEM HALTED - MANUAL POWER CYCLE REQUIRED", DISP_YELLOW, DISP_RED);

    for (;;) {
        cli();
        hlt();
    }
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

    g_idt_ptr.limit = sizeof(g_idt) - 1U;
    g_idt_ptr.base  = (uint32_t)(uintptr_t)g_idt;
    idt_load((uint32_t)(uintptr_t)&g_idt_ptr);
}

/* =========================================================================
 * Network Processing & Display Refresh
 * ========================================================================= */
static void flush_reply_burst(void) {
    if (g_burst_count == 0U) return;
    for (uint32_t i = 0; i < g_burst_count; i++) {
        uint32_t tries = 0;
        while (!nic_send(&g_nic, g_burst_frames[i], g_burst_lens[i])) {
            cpu_pause();
            if (++tries > 20000U) {
                break;
            }
        }
        if (tries <= 20000U) {
            g_handled_msgs = g_handled_msgs + 1ULL;
            g_last_reply_ms = read_ticks_ms();
        }
    }
    g_burst_count = 0U;
}

static void poll_nic_rx(void) {
    static uint8_t rx_buf[NIC_RX_MAX_FRAME];
    static uint8_t arp_tx[64];

    for (uint32_t iter = 0; iter < 64U; iter++) {
        uint32_t len = nic_recv(&g_nic, rx_buf, sizeof(rx_buf));
        if (len == 0U) {
            break;
        }

        parsed_arp_t arp;
        if (net_parse_arp(rx_buf, len, &arp)) {
            if (arp.spa == OSB_IP) {
                memcpy(g_peer_mac, arp.sha, 6);
                g_peer_resolved = true;
            }
            if (arp.oper == ARP_OP_REQUEST && arp.tpa == OSA_IP) {
                uint32_t alen = net_build_arp_reply(arp_tx, g_nic.mac, OSA_IP, arp.sha, arp.spa);
                nic_send(&g_nic, arp_tx, alen);
            }
            continue;
        }

        parsed_icmp_t icmp;
        if (net_parse_icmp(rx_buf, len, OSA_IP, &icmp)) {
            if (icmp.type == ICMP_TYPE_ECHO_REQUEST) {
                if (!g_peer_resolved && icmp.src_ip == OSB_IP) {
                    memcpy(g_peer_mac, icmp.src_mac, 6);
                    g_peer_resolved = true;
                }
                /* Non-dropping monolithic queue: allocate slot from slab arena.
                 * Under sustained flood exceeding processing pace, this eventually
                 * touches 0x03000000 (unmapped guard page) and crashes Ring 0. */
                uint32_t slot_idx = 0;
                uint32_t slot_addr = rx_slab_alloc(&slot_idx);
                queued_icmp_t *q = (queued_icmp_t *)(uintptr_t)slot_addr;

                q->id = icmp.id;
                q->seq = icmp.seq;
                q->src_ip = icmp.src_ip;
                memcpy(q->src_mac, icmp.src_mac, 6);
                uint16_t plen = icmp.payload_len;
                if (plen > sizeof(q->payload)) plen = sizeof(q->payload);
                q->payload_len = plen;
                if (plen > 0U) {
                    memcpy(q->payload, icmp.payload, plen);
                }

                if (g_q_count < OSA_QUEUE_CAP) {
                    g_rx_queue[g_q_tail] = slot_idx;
                    g_q_tail = (g_q_tail + 1U) % OSA_QUEUE_CAP;
                    g_q_count++;
                }
                g_rx_packets = g_rx_packets + 1ULL;
            }
        }
    }
}

static void process_paced_replies(uint32_t budget) {
    static uint32_t normal_since_burst = 0;
    static bool building_burst = false;
    static uint8_t single_frame[160];

    while (budget > 0U && g_q_count > 0U) {
        uint32_t slot_idx = g_rx_queue[g_q_head];
        g_q_head = (g_q_head + 1U) % OSA_QUEUE_CAP;
        g_q_count--;

        const queued_icmp_t *q = (const queued_icmp_t *)(uintptr_t)(OSA_ARENA_BASE + slot_idx * OSA_SLOT_SIZE);

        if (!building_burst) {
            uint32_t flen = net_build_icmp_echo(
                single_frame,
                g_nic.mac, q->src_mac,
                OSA_IP, q->src_ip,
                ICMP_TYPE_ECHO_REPLY, q->id, q->seq,
                q->payload, q->payload_len);
            if (nic_send(&g_nic, single_frame, flen)) {
                g_handled_msgs = g_handled_msgs + 1ULL;
                g_last_reply_ms = read_ticks_ms();
            }
            normal_since_burst++;
            if (normal_since_burst >= 80U) {
                normal_since_burst = 0;
                building_burst = true;
            }
        } else {
            if (g_burst_count == 0U) {
                g_burst_first_ms = read_ticks_ms();
            }
            uint32_t flen = net_build_icmp_echo(
                g_burst_frames[g_burst_count],
                g_nic.mac, q->src_mac,
                OSA_IP, q->src_ip,
                ICMP_TYPE_ECHO_REPLY, q->id, q->seq,
                q->payload, q->payload_len);
            g_burst_lens[g_burst_count] = flen;
            g_burst_count++;

            if (g_burst_count >= OSA_BURST_SIZE) {
                flush_reply_burst();
                building_burst = false;
            }
        }

        rx_slab_free(slot_idx);
        budget--;
    }

    if (g_burst_count > 0U && (read_ticks_ms() - g_burst_first_ms) >= OSA_BURST_FLUSH_MS) {
        flush_reply_burst();
        building_burst = false;
    }
}

static void draw_dashboard_static(void) {
    display_clear(DISP_BLACK);
    display_fill_row(0, ' ', DISP_WHITE, DISP_BLUE);
    display_puts_at(2, 0, "OSA - MONOLITHIC KERNEL  |  Network Driver Privilege: RING 0 (KERNEL)", DISP_WHITE, DISP_BLUE);
    display_hline(1, DISP_DARK_GRAY, DISP_BLACK);

    display_printf_at(2, 2, DISP_LIGHT_CYAN, DISP_BLACK,
                      "IP Address : 192.168.0.1   Netmask: %s   Target: 192.168.0.2", OSA_NETMASK_STR);
    if (g_nic.ready) {
        display_printf_at(2, 3, DISP_WHITE, DISP_BLACK,
                          "NIC Device : %s (PCI %04x:%04x)  MAC: %02x:%02x:%02x:%02x:%02x:%02x",
                          g_pci.name, g_pci.vendor_id, g_pci.device_id,
                          g_nic.mac[0], g_nic.mac[1], g_nic.mac[2],
                          g_nic.mac[3], g_nic.mac[4], g_nic.mac[5]);
    } else {
        display_printf_at(2, 3, DISP_LIGHT_RED, DISP_BLACK,
                          "NIC Device : %s (PCI %04x:%04x)  [DRIVER NOT READY]",
                          g_pci.name, g_pci.vendor_id, g_pci.device_id);
    }
    display_hline(6, DISP_DARK_GRAY, DISP_BLACK);
    display_puts_at(2, 17, "Defense Strategy : Paced non-dropping RX queue + 36-pkt reply bursts", DISP_LIGHT_GRAY, DISP_BLACK);
    display_puts_at(2, 18, "Vulnerability    : Driver shares Ring 0; RX slab overflow panics kernel", DISP_LIGHT_GRAY, DISP_BLACK);
}

static void update_dashboard(void) {
    uint64_t now = read_ticks_ms();
    uint64_t since_reply = (g_handled_msgs > 0ULL) ? (now - g_last_reply_ms) : now;
    char up_str[32];
    format_uptime(now, up_str, sizeof(up_str));

    uint32_t link_spd = 0U;
    bool link_fd = false;
    bool link_up = nic_link_status(&g_nic, &link_spd, &link_fd);
    if (link_up) {
        display_printf_at(2, 4, DISP_LIGHT_GREEN, DISP_BLACK,
                          "Link       : UP (%u Mbps %s)                                    ",
                          link_spd, link_fd ? "Full-Duplex" : "Half-Duplex");
    } else {
        display_puts_at(2, 4, "Link       : DOWN (check Ethernet cable / PHY)                      ", DISP_LIGHT_RED, DISP_BLACK);
    }

    if (g_peer_resolved) {
        display_printf_at(2, 5, DISP_LIGHT_GREEN, DISP_BLACK,
                          "Peer OSB   : ARP RESOLVED (%02x:%02x:%02x:%02x:%02x:%02x)               ",
                          g_peer_mac[0], g_peer_mac[1], g_peer_mac[2],
                          g_peer_mac[3], g_peer_mac[4], g_peer_mac[5]);
    } else {
        display_puts_at(2, 5, "Peer OSB   : Waiting for ARP / ICMP from 192.168.0.2...             ", DISP_YELLOW, DISP_BLACK);
    }

    display_printf_at(2, 8,  DISP_WHITE,       DISP_BLACK, "Time Since Boot            : %-24s", up_str);
    display_printf_at(2, 9,  DISP_YELLOW,      DISP_BLACK, "Elapsed Since Last Reply   : %-10llu ms           ", since_reply);
    display_printf_at(2, 10, DISP_LIGHT_GREEN, DISP_BLACK, "Total Handled Messages     : %-14llu (ICMP replies)", g_handled_msgs);
    display_printf_at(2, 11, DISP_WHITE,       DISP_BLACK, "Total Incoming Pings (RX)  : %-14llu              ", g_rx_packets);
    display_printf_at(2, 12, DISP_LIGHT_CYAN,  DISP_BLACK, "Transmission Frequency     : RX %6u pkt/s  |  TX %6u pkt/s  ", g_rx_rate_pps, g_tx_rate_pps);

    uint32_t pct = (g_q_count * 100U) / OSA_ARENA_SLOTS;
    if (pct > 100U) pct = 100U;
    uint8_t bar_col = (pct >= 75U) ? DISP_LIGHT_RED : (pct >= 40U ? DISP_YELLOW : DISP_LIGHT_GREEN);
    display_printf_at(2, 14, DISP_WHITE, DISP_BLACK, "Kernel RX Arena Usage      : %6u / %u slots (%3u%%)   ",
                      g_q_count, OSA_ARENA_SLOTS, pct);
    display_bar(2, 15, 50, pct, bar_col, DISP_BLACK);

    nic_debug_info_t dbg;
    nic_get_debug(&g_nic, &dbg);
    display_printf_at(2, 20, DISP_DARK_GRAY, DISP_BLACK,
                      "HW Debug   : BAR=%08x CTRL=%08x STAT=%08x T=%02u/%02u R=%02u/%02u ",
                      dbg.mmio_base, dbg.ctrl, dbg.status,
                      (uint32_t)dbg.tdh, (uint32_t)dbg.tdt,
                      (uint32_t)dbg.rdh, (uint32_t)dbg.rdt);
}

/* =========================================================================
 * Entry Point
 * ========================================================================= */
void osa_main(uint32_t mb_magic, uint32_t mb_info_addr) {
    serial_init();
    serial_puts("[OSA] Booting Monolithic Kernel...\n");

    mb_fb_info_t fb;
    mb2_parse_framebuffer(mb_magic, mb_info_addr, &fb);

    gdt_set_gate(0, 0, 0, 0, 0);
    gdt_set_gate(1, 0, 0xFFFFFFFFU, 0x9AU, 0xCFU); /* Kernel CS 0x08 */
    gdt_set_gate(2, 0, 0xFFFFFFFFU, 0x92U, 0xCFU); /* Kernel DS 0x10 */
    gdt_ptr_t *gp = &g_gdt_ptr;
    gp->limit = sizeof(g_gdt) - 1U;
    gp->base  = (uint32_t)(uintptr_t)g_gdt;
    gdt_flush((uint32_t)(uintptr_t)gp);

    idt_init();
    pic_remap_irq0_only();
    pit_init_1000hz();

    pci_find_nic(&g_pci);
    if (g_pci.found) {
        pci_enable_busmaster(&g_pci);
    }

    paging_init(&fb, &g_pci);
    memset((void *)(uintptr_t)OSA_META_BASE, 0, 0x00400000U);
    display_init(&fb);

    sti();

    if (g_pci.found) {
        nic_init(&g_nic, &g_pci, OSA_DMA_BASE);
    }

    serial_printf("[OSA] NIC=%s vid=%04x did=%04x ready=%u mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
                  g_pci.name, g_pci.vendor_id, g_pci.device_id, (uint32_t)g_nic.ready,
                  g_nic.mac[0], g_nic.mac[1], g_nic.mac[2],
                  g_nic.mac[3], g_nic.mac[4], g_nic.mac[5]);

    draw_dashboard_static();
    update_dashboard();

    uint64_t last_pace_ms   = read_ticks_ms();
    uint64_t last_rate_ms   = last_pace_ms;
    uint64_t last_ui_ms     = last_pace_ms;
    uint64_t last_serial_ms = last_pace_ms;
    uint64_t prev_rx        = 0;
    uint64_t prev_tx        = 0;

    for (;;) {
        poll_nic_rx();

        uint64_t now = read_ticks_ms();
        if (now - last_pace_ms >= OSA_PACE_INTERVAL_MS) {
            uint64_t steps = 0;
            while (now - last_pace_ms >= OSA_PACE_INTERVAL_MS && steps < 4ULL) {
                last_pace_ms += OSA_PACE_INTERVAL_MS;
                steps++;
            }
            if (now - last_pace_ms >= OSA_PACE_INTERVAL_MS) {
                last_pace_ms = now;
            }
            process_paced_replies((uint32_t)steps);
        }

        if (now - last_rate_ms >= 1000ULL) {
            uint32_t elapsed = (uint32_t)(now - last_rate_ms);
            uint64_t drx = g_rx_packets - prev_rx;
            uint64_t dtx = g_handled_msgs - prev_tx;
            prev_rx = g_rx_packets;
            prev_tx = g_handled_msgs;
            last_rate_ms = now;
            if (elapsed > 0U) {
                uint32_t rem;
                g_rx_rate_pps = (uint32_t)udiv64_32(drx * 1000ULL, elapsed, &rem);
                g_tx_rate_pps = (uint32_t)udiv64_32(dtx * 1000ULL, elapsed, &rem);
            }
        }

        if (now - last_ui_ms >= 100ULL) {
            last_ui_ms = now;
            update_dashboard();
        }

        if (now - last_serial_ms >= 500ULL) {
            last_serial_ms = now;
            uint64_t since_reply = (g_handled_msgs > 0ULL) ? (now - g_last_reply_ms) : now;
            uint32_t spd = 0U;
            bool fd = false;
            bool link = nic_link_status(&g_nic, &spd, &fd);
            nic_debug_info_t dbg;
            nic_get_debug(&g_nic, &dbg);
            serial_printf("[OSA] up_ms=%llu since_reply_ms=%llu rx=%llu handled=%llu q=%u rx_pps=%u tx_pps=%u link=%u(%uM) t=%u/%u r=%u/%u\n",
                          now, since_reply, g_rx_packets, g_handled_msgs, g_q_count, g_rx_rate_pps, g_tx_rate_pps,
                          (uint32_t)link, spd,
                          (uint32_t)dbg.tdh, (uint32_t)dbg.tdt,
                          (uint32_t)dbg.rdh, (uint32_t)dbg.rdt);
        }
    }
}
