.section .multiboot, "a"
.align 8
mb2_header_start:
    .long 0xE85250D6                                /* Multiboot2 magic */
    .long 0                                         /* Architecture: i386 */
    .long mb2_header_end - mb2_header_start         /* Header length */
    .long -(0xE85250D6 + 0 + (mb2_header_end - mb2_header_start))

    /* Framebuffer request tag (type = 5, flags = 1 optional for VGA text fallback) */
    .align 8
    .short 5
    .short 1
    .long 20
    .long 800
    .long 600
    .long 32

    /* End tag (type = 0) */
    .align 8
    .short 0
    .short 0
    .long 8
mb2_header_end:

.section .bss
.align 16
stack_bottom:
    .skip 65536
stack_top:

.section .text
.global _start
.extern osb_main
_start:
    cli
    movl $stack_top, %esp
    xorl %ebp, %ebp
    pushl %ebx              /* arg2: multiboot2 info address */
    pushl %eax              /* arg1: multiboot2 magic */
    call osb_main
1:
    cli
    hlt
    jmp 1b
