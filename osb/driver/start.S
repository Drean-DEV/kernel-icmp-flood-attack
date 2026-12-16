.section .text.start, "ax"
.global _start
.extern driver_main
_start:
    call driver_main
    ud2

.section .text

.global sys_get_ticks_ms
sys_get_ticks_ms:
    movl $1, %eax
    int $0x80
    ret

.global sys_get_nic_info
sys_get_nic_info:
    pushl %ebx
    movl $2, %eax
    movl 8(%esp), %ebx
    int $0x80
    popl %ebx
    ret

.global sys_io_in
sys_io_in:
    pushl %ebx
    movl $3, %eax
    movl 8(%esp), %ebx
    movl 12(%esp), %ecx
    int $0x80
    popl %ebx
    ret

.global sys_io_out
sys_io_out:
    pushl %ebx
    movl $4, %eax
    movl 8(%esp), %ebx
    movl 12(%esp), %ecx
    movl 16(%esp), %edx
    int $0x80
    popl %ebx
    ret

.global sys_report_stats
sys_report_stats:
    pushl %ebx
    movl $5, %eax
    movl 8(%esp), %ebx
    int $0x80
    popl %ebx
    ret

.global sys_pci_enable_busmaster
sys_pci_enable_busmaster:
    movl $6, %eax
    int $0x80
    ret

.global sys_log
sys_log:
    pushl %ebx
    movl $7, %eax
    movl 8(%esp), %ebx
    int $0x80
    popl %ebx
    ret

.global sys_sleep_ms
sys_sleep_ms:
    pushl %ebx
    movl $8, %eax
    movl 8(%esp), %ebx
    int $0x80
    popl %ebx
    ret
