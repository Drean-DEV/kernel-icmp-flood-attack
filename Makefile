CC      := gcc
AS      := gcc
LD      := ld
OBJCOPY := objcopy

CFLAGS  := -m32 -ffreestanding -O2 -Wall -Wextra -fno-stack-protector -fno-pic -fno-pie -mno-sse -mno-sse2 -mno-mmx -nostdlib
ASFLAGS := -m32
LDFLAGS := -m elf_i386 -nostdlib

COMMON_SRCS := common/string.c common/serial.c common/display.c common/pci.c common/net_proto.c

# -------------------------------------------------------------------------
# OSA (Monolithic Kernel)
# -------------------------------------------------------------------------
OSA_C_SRCS  := $(COMMON_SRCS) common/nic.c osa/kernel.c
OSA_S_SRCS  := osa/boot.S osa/interrupts.S
OSA_OBJS    := $(patsubst %.c,build/osa/%.o,$(OSA_C_SRCS)) $(patsubst %.S,build/osa/%.o,$(OSA_S_SRCS))

# -------------------------------------------------------------------------
# OSB Ring-3 Network Driver
# -------------------------------------------------------------------------
DRV_C_SRCS  := $(COMMON_SRCS) common/nic.c osb/driver/net_driver.c
DRV_S_SRCS  := osb/driver/start.S
DRV_OBJS    := $(patsubst %.c,build/osb_drv/%.o,$(DRV_C_SRCS)) $(patsubst %.S,build/osb_drv/%.o,$(DRV_S_SRCS))

# -------------------------------------------------------------------------
# OSB Microkernel
# -------------------------------------------------------------------------
OSB_C_SRCS  := $(COMMON_SRCS) osb/kernel/microkernel.c
OSB_S_SRCS  := osb/kernel/boot.S osb/kernel/interrupts.S osb/kernel/driver_blob.S
OSB_OBJS    := $(patsubst %.c,build/osb_kern/%.o,$(OSB_C_SRCS)) $(patsubst %.S,build/osb_kern/%.o,$(OSB_S_SRCS))

.PHONY: all clean verify-mb2

all: build/osa.iso build/osb.iso verify-mb2

# --- OSA compile rules ---
build/osa/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/osa/%.o: %.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

build/osa.elf: $(OSA_OBJS) osa/linker.ld
	$(LD) $(LDFLAGS) -T osa/linker.ld $(OSA_OBJS) -o $@

# --- OSB Ring-3 Driver compile rules ---
build/osb_drv/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DNIC_RING3_SYSCALL -c $< -o $@

build/osb_drv/%.o: %.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

build/osb_netdrv.elf: $(DRV_OBJS) osb/driver/driver.ld
	$(LD) $(LDFLAGS) -T osb/driver/driver.ld $(DRV_OBJS) -o $@

build/osb_netdrv.bin: build/osb_netdrv.elf
	$(OBJCOPY) -O binary $< $@

# --- OSB Microkernel compile rules ---
build/osb_kern/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/osb_kern/osb/kernel/driver_blob.o: osb/kernel/driver_blob.S build/osb_netdrv.bin
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

build/osb_kern/%.o: %.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

build/osb.elf: $(OSB_OBJS) osb/kernel/linker.ld
	$(LD) $(LDFLAGS) -T osb/kernel/linker.ld $(OSB_OBJS) -o $@

# --- Verify Multiboot2 ---
verify-mb2: build/osa.elf build/osb.elf
	grub-file --is-x86-multiboot2 build/osa.elf
	grub-file --is-x86-multiboot2 build/osb.elf
	@echo "Multiboot2 verification passed for osa.elf and osb.elf"

# --- Hybrid BIOS+UEFI ISOs ---
build/osa.iso: build/osa.elf osa/grub.cfg
	@rm -rf build/iso_osa
	@mkdir -p build/iso_osa/boot/grub
	cp build/osa.elf build/iso_osa/boot/osa.elf
	cp osa/grub.cfg build/iso_osa/boot/grub/grub.cfg
	grub-mkrescue -o $@ build/iso_osa -- -boot_image any mbr_force_bootable=on

build/osb.iso: build/osb.elf osb/kernel/grub.cfg
	@rm -rf build/iso_osb
	@mkdir -p build/iso_osb/boot/grub
	cp build/osb.elf build/iso_osb/boot/osb.elf
	cp osb/kernel/grub.cfg build/iso_osb/boot/grub/grub.cfg
	grub-mkrescue -o $@ build/iso_osb -- -boot_image any mbr_force_bootable=on

clean:
	rm -rf build
