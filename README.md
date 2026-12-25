# darwin-bcm2711
Booting macOS 15 (XNU / Darwin 24.6.0) on the Raspberry Pi 4B (BCM2711) via binary translation &amp; custom EL2 stub.
# darwin-bcm2711

Experimental port of Apple's XNU kernel (**Darwin 24.6.0 / macOS 15.6.1**) running natively on the **Raspberry Pi 4 Model B (BCM2711 / Cortex-A72)** via binary translation and a minimal EL2 hypervisor stub.

> **Note:** This is an active low-level systems engineering project. It does not currently provide a graphical desktop, USB mass storage, or persistent filesystem drivers.

---

## Bring-Up Status

| Subsystem | QEMU (`raspi4b`) | Hardware (Pi 4B 4GB) | Details |
| :--- | :---: | :---: | :--- |
| **EL2 monitor / loader** | `WORKING` | `WORKING` | Shadow page tables (16 KB to 4 KB), GICv3 on GIC-400, timers, emulation of missing instructions |
| **XNU kernel (`24.6.0`)** | `WORKING` | `WORKING` | Static binary translation of `arm64e` PAC, LSE and crypto instructions |
| **Root ramdisk mount** | `WORKING` | `WORKING` | Apple's restore ramdisk (APFS) in memory |
| **`launchd` (PID 1)** | `WORKING` | `WORKING` | Starts Apple's ramdisk programs; `restored_external` runs until it waits for USB |
| **HDMI text console** | `WORKING` | `WORKING` | The v5 logo, 1080p mode and smaller text are only tested in QEMU |
| **Boot log on the USB stick** | `WORKING` | `UNTESTED` | The monitor's own PCIe / xHCI / FAT32 driver writes `LOG.TXT`; QEMU uses a simplified PCIe bridge |
| **Interactive shell** | `NOT STARTED` | `NOT STARTED` | |
| **Disk for the full system** | `IN PROGRESS` | `NOT STARTED` | The macOS 15.6.1 system image downloads and decrypts (`tools/system.py`); it does not boot yet |
| **USB keyboard and mouse in macOS** | `IN PROGRESS` | `UNTESTED` | The monitor reads boot-protocol USB keyboards and mice and gives macOS two virtio input devices (Apple's AppleVirtIOInput); in QEMU macOS's driver takes the events, typing on the desktop is not tested yet |
| **More than one CPU core** | `UNTESTED` | `UNTESTED` | Boots with one |
| **Graphics (VideoCore VI)** | `NOT STARTED` | `NOT STARTED` | There is no Metal driver for this GPU; the desktop depends on it |

"Hardware" is one Pi 4B 4 GB, revision 1.5, booted from a USB stick with v4 on 2026-12-24.

---

## Architecture Overview

The Broadcom BCM2711 is an ARMv8.0-A SoC and lacks hardware support for Apple-specific silicon extensions such as Pointer Authentication Codes (PAC) and the Apple Interrupt Controller (AIC). Booting a stock Apple `VMAPPLE` kernelcache requires three core components:

1. **Binary Translator (`arm64e` -> `arm64`):** Rewrites PAC instructions into standard ARMv8.0 instructions/NOPs across the kernelcache and userland Mach-O binaries.
2. **EL2 Hypervisor Stub:** Runs in EL2 to trap PSCI calls, emulate minimal Apple platform registers, and forward interrupts to the BCM2711 **GIC-400** and **PL011 UART**.
3. **Memory & Boot Adjustments:** Patches XNU's userland entry path, disables Secure Enclave (SEP) initialization waits, and tunes memory layout for 4 GB RAM configurations.

---

## Hardware & Build Requirements

* **Host:** macOS (Apple Silicon recommended) with Xcode Command Line Tools installed to extract and patch your own `kernelcache` and ramdisk.
* **Target:** Raspberry Pi 4 Model B (4 GB or 8 GB RAM) with USB-boot enabled in the EEPROM bootloader.
* **Serial Debug:** 3.3V USB-to-TTL UART adapter wired to `GPIO 14` (TX), `GPIO 15` (RX), and `GND`.
* **Boot Media:** USB 3.0 flash drive (connected to the blue USB 3.0 ports).

---

## Quick Start (Serial Console)

Connect your USB-to-TTL adapter to your Mac and open a serial session at `115200` baud before powering on the Raspberry Pi:

```bash
screen /dev/tty.usbserial-* 115200
```

Build the image on a Mac (or Linux with Python 3.9+, `curl` and `liblzfse1`). It downloads about 180 MB from Apple and Raspberry Pi:

```bash
bash build.sh
```

Then write `build/malum-pi4-sd.img` to a USB stick or SD card with Raspberry Pi Imager ("Use custom"). **This erases the drive.**
Do not share the image: it contains Apple's files. The detailed guide, in Spanish, is [docs/GUIA.md](docs/GUIA.md).

### Full system on a USB stick (Mac only)

```bash
bash build.sh --completo            # asks which stick, then writes it (32 GB or more; it is erased)
bash build.sh --completo --imagen   # or: build/malum-pi4-completo.img (29 GB) for Raspberry Pi Imager
```

It downloads and decrypts the macOS 15.6.1 System and SystemOS cryptex images (about 15 GB, with Apple's own `aea`;
the key is unwrapped by `tools/aeakey.py`), builds the disk macOS boots from with the Mac's `hdiutil`, `diskutil` and
`ditto` (`tools/disk.py`), and writes the boot partition and that disk to the stick (`tools/stick.py`). It takes 30 to 90
minutes and about 40 GB of free space (60 GB with `--imagen`); it asks for the Mac's password. This is the disk that reached
the login screen in QEMU; it has not booted on a real Pi yet. User `pi`, password `raspberry`.

---

## Roadmap

- [x] Boot Darwin 24.6.0 kernel to VFS ramdisk mount under QEMU `raspi4b`
- [x] Bypass Secure Enclave timeouts and optimize early boot timing
- [x] Run `launchd` and Apple's ramdisk programs
- [x] Boot from a USB stick on a physical Pi 4B
- [x] Show the boot text over HDMI
- [ ] Save the boot log to the USB stick on the physical board (works in QEMU)
- [ ] Give macOS a disk, backed by the USB stick
- [ ] Boot the full macOS 15.6.1 system
- [ ] USB keyboard and mouse
- [ ] Graphics and desktop

---

## Disclaimer

**This repository does not contain or distribute any copyrighted binaries, kernelcaches, firmware, or proprietary assets belonging to Apple Inc.**

Except for the parts listed under Credits, the source code and tooling in this repository are original works created for interoperability research and educational purposes. You must supply your own legitimately obtained macOS installation files from genuine Apple hardware.

macOS, XNU, and Darwin are trademarks of Apple Inc. Raspberry Pi is a trademark of Raspberry Pi Ltd.

---

## License

This project is licensed under the [MIT License](LICENSE).

### Credits

- [ProjectMalum](https://github.com/Cam396/ProjectMalum) (Cam396, MIT, [LICENSE.malum](LICENSE.malum)): `xlate/appledt.py`, `xlate/nvram.py`, `xlate/fat32.py`, `tools/macos_account.py` and many of the ideas.
- font8x8 by Daniel Hepper (public domain): `el2/font.h`.
- Simple Icons (CC0): the outline in `tools/logo.py`.
