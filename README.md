# Microkernel vs monolithic kernel

This project implements two minimal 32-bit x86 operating systems, OSA (a monolithic kernel) and OSB (a microkernel), to compare how each behaves under a mutual ICMP flood attack.

## Architecture overview

| Feature | OSA (`192.168.0.1`) | OSB (`192.168.0.2`) |
|---|---|---|
| Kernel model | Monolithic kernel | Microkernel |
| Network driver privilege | Ring 0 (kernel space) | Ring 3 (`CPL=3`, `IOPL=0` user space) |
| Isolation | Shared kernel address space | Hardware paging (`USER=0` kernel), TSS, and syscall gate (`int 0x80`) |
| Attack behavior | Paced non-dropping RX queue with 36-packet counter-attack reply bursts | Maximum-rate ICMP Echo Request flood (`ping`) |
| Crash behavior | RX slab overflow hits guard page `0x03000000` and triggers an unrecoverable kernel panic | Burst RX overflow hits user guard page `0x00581000`; microkernel traps `#PF` and restarts the driver |

## Supported hardware

Both images are hybrid Legacy BIOS and UEFI Multiboot2 ISOs built with `grub-mkrescue` and an active `0x80` MBR boot flag. Disable Secure Boot before booting from USB.

Supported network controllers:
- Intel I219-LM (`8086:15d7`, PCH-SPT/KBL `e1000e`). Initialization handles the PCI D3hot-to-D0 recovery delay, `INTx` disable, 16550A COM1 probing (to avoid LPC stalls on laptops without COM1), pre- and post-reset `FEXTNVM11.DISABLE_MULR_FIX`, TX ring drain before reset, `IOSFPC.RDMTS_HEX` and `TARC0.CB_MULTIQ_2_REQ` silicon errata workarounds, `CTRL_EXT.DRV_LOAD`, legacy immediate write-back via `RFCTL`/`RXCSUM`/`RDTR`/`RADV`, `RXDCTL`/`TXDCTL` queue thresholds, MAC-only reset, live `HW Debug` register output, and live PHY link and speed reporting.
- Intel `e1000` / `e1000e` (`0x8086`), Realtek `RTL8139` (`0x10EC:0x8139`), and Realtek `RTL8168`/`RTL8169` (`0x10EC:0x8168`/`0x8169`).

Display output uses a Multiboot2 RGB linear framebuffer (`1024x768` or `800x600`, with an optional framebuffer tag and a GRUB VGA text fallback menu entry), falling back automatically to 80x25 VGA text mode while showing live Ethernet PHY link and speed status.

## Phase 1: Build and simulate in QEMU (Windows and WSL Ubuntu)

```powershell
# Build build/osa.iso and build/osb.iso
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1

# Launch two interactive QEMU windows side-by-side (e1000e, e1000, or rtl8139)
powershell -ExecutionPolicy Bypass -File .\scripts\run_qemu.ps1 -Nic e1000e

# Run automated headless verification tests
powershell -ExecutionPolicy Bypass -File .\scripts\test_qemu.ps1 -Nic e1000e
powershell -ExecutionPolicy Bypass -File .\scripts\test_qemu.ps1 -Nic e1000
powershell -ExecutionPolicy Bypass -File .\scripts\test_qemu.ps1 -Nic rtl8139
powershell -ExecutionPolicy Bypass -File .\scripts\test_extensive.ps1
```

## Phase 2: Physical laptop deployment (Intel I219-LM `8086:15d7`)

1. Flash the ISOs to two USB drives.
   - On Linux/WSL: `sudo dd if=build/osa.iso of=/dev/sdX bs=4M status=progress oflag=sync` (and write `osb.iso` to the second USB).
   - On Windows (Rufus): pick the ISO and choose DD Image mode when prompted; do not use ISO or FAT32 copy mode.
2. Adjust laptop BIOS/UEFI settings.
   - Disable Secure Boot (the GRUB2/Multiboot2 kernels are unsigned).
   - Either Legacy Boot Mode (CSM) or UEFI works with the hybrid ISOs (`0x80` active MBR flag and GPT EFI System Partition).
   - Make sure the onboard Ethernet NIC is enabled in BIOS, and turn off Deep Sleep or Wake-on-LAN if those options are present.
3. Plug an Ethernet cable directly between the two laptops' RJ-45 ports (auto-MDI/X handles standard Cat5e and Cat6 patch cables).
4. Boot OSA on Laptop A and OSB on Laptop B, then watch both displays:
   - Each screen shows `Intel I219-LM (e1000e) (PCI 8086:15d7)`, the MAC address, a live `Link : UP (1000 Mbps Full-Duplex)` status line, and a bottom `HW Debug` line (`BAR=... CTRL=... STAT=... T=... R=...`).
   - OSB floods ICMP Echo Requests while OSA replies with paced 36-packet bursts and stores incoming requests in a 32 MB (262,144-slot) non-dropping kernel RX arena.
   - OSB's Ring-3 driver periodically faults on reply bursts (`cr2=0x00581000`) and restarts automatically, incrementing `Driver Restarts` and briefly spiking `Elapsed Since Last Reply`.
   - Once OSA's kernel RX arena fills (`262144 / 262144` slots, hitting guard page `0x03000000`), OSA halts on a red "UNRECOVERABLE MONOLITHIC KERNEL PANIC" screen while OSB stays up with `Elapsed Since Last Reply` climbing continuously.
