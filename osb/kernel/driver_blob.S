.section .rodata
.align 16
.global _driver_blob_start
.global _driver_blob_end
_driver_blob_start:
    .incbin "build/osb_netdrv.bin"
_driver_blob_end:
