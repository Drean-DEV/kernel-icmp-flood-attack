ENTRY(_start)

SECTIONS
{
    . = 0x00400000;

    .text : {
        KEEP(*(.text.start))
        *(.text*)
    }

    .rodata ALIGN(16) : {
        *(.rodata*)
    }

    .data ALIGN(16) : {
        *(.data*)
    }

    .bss ALIGN(16) : {
        *(COMMON)
        *(.bss*)
    }
}
