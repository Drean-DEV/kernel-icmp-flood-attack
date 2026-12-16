.section .text
.global gdt_flush
.global tss_flush
.global idt_load
.global enter_usermode
.global supervisor_return_from_fault

.extern g_sup_esp
.extern g_sup_ebp
.extern osb_isr_handler

gdt_flush:
    movl 4(%esp), %eax
    lgdt (%eax)
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    ljmp $0x08, $1f
1:
    ret

tss_flush:
    movw $0x28, %ax
    ltr %ax
    ret

idt_load:
    movl 4(%esp), %eax
    lidt (%eax)
    ret

/* void enter_usermode(uint32_t entry, uint32_t user_esp) */
enter_usermode:
    movl 4(%esp), %eax      /* entry */
    movl 8(%esp), %ecx      /* user_esp */
    pushl %ebx
    pushl %esi
    pushl %edi
    movl %esp, g_sup_esp
    movl %ebp, g_sup_ebp

    movw $0x23, %dx         /* User DS (0x20 | RPL 3) */
    movw %dx, %ds
    movw %dx, %es
    movw %dx, %fs
    movw %dx, %gs

    pushl $0x23             /* SS */
    pushl %ecx              /* ESP */
    pushl $0x00000202       /* EFLAGS: IF=1, IOPL=0 */
    pushl $0x1B             /* CS (0x18 | RPL 3) */
    pushl %eax              /* EIP */
    iret

/* Called from Ring-0 fault handler when CPL=3 driver crashes */
supervisor_return_from_fault:
    movl g_sup_ebp, %ebp
    movl g_sup_esp, %esp
    popl %edi
    popl %esi
    popl %ebx
    sti
    ret

.macro ISR_NOERR num
.global isr\num
isr\num:
    pushl $0
    pushl $\num
    jmp isr_common
.endm

.macro ISR_ERR num
.global isr\num
isr\num:
    pushl $\num
    jmp isr_common
.endm

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31

.global irq0_stub
irq0_stub:
    pushl $0
    pushl $32
    jmp isr_common

.global irq_spurious_master
irq_spurious_master:
    iret

.global irq_spurious_slave
irq_spurious_slave:
    pushl %eax
    movb $0x20, %al
    outb %al, $0x20
    popl %eax
    iret

.global syscall_stub
syscall_stub:
    pushl $0
    pushl $0x80
    jmp isr_common

isr_common:
    cld
    pushal
    xorl %eax, %eax
    movw %ds, %ax
    pushl %eax

    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs

    pushl %esp
    call osb_isr_handler
    addl $4, %esp

    popl %eax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs

    popal
    addl $8, %esp
    iret
