# darwin-bcm2711
Booting macOS 15 (XNU / Darwin 24.6.0) on the Raspberry Pi 4B (BCM2711) via binary translation &amp; custom EL2 stub.
# xnu-rpi4

![Target](https://shields.io)
![Kernel](https://shields.io)
![License](https://shields.io)
![Status](https://shields.io)

Experimental port of Apple's XNU kernel (**Darwin 24.6.0 / macOS 15.6.1**) running natively on the **Raspberry Pi 4 Model B (BCM2711 / Cortex-A72)** via binary translation and a minimal EL2 hypervisor stub.

> **Note:** This is an active low-level systems engineering project. It does not currently provide a graphical desktop, USB mass storage, or persistent filesystem drivers.

---

## Bring-Up Status

| Subsystem | QEMU (`raspi4b`) | Hardware (Pi 4B 4GB) | Details |
| :--- | :---: | :---: | :--- |
| **EL2 Stub / Bootloader** | `WORKING` | `TESTING` | Routes GIC-400 interrupts, ARM generic timers, and PL011 UART |
| **XNU Kernel (`24.6.0`)** | `WORKING` | `TESTING` | Static binary translation of `arm64e` PAC instructions to `arm64` |
| **Root Ramdisk Mount** | `WORKING` | `PENDING` | VFS mounts Apple base ramdisk in memory |
| **`launchd` (PID 1)** | `IN PROGRESS` | `PENDING` | Secure Enclave timeouts bypassed; debugging userland page unmapping |
| **Serial Console (`sh`)** | `PENDING` | `PENDING` | PL011 UART output on GPIO 14/15 (115200 8N1) |
| **Storage (eMMC2 / VL805)** | `NOT STARTED` | `NOT STARTED` | Requires custom IOKit driver for SDHCI or PCIe XHCI |
| **Graphics (VideoCore VI)** | `NOT STARTED` | `NOT STARTED` | Requires framebuffer / Metal-to-V3D translation layer |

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

*(Build scripts and SD/USB image generation instructions will be documented here once userland `launchd` execution is stabilized.)*

---

## Roadmap

- [x] Boot Darwin 24.6.0 kernel to VFS ramdisk mount under QEMU `raspi4b`
- [x] Bypass Secure Enclave timeouts and optimize early boot timing
- [ ] Resolve userland page unmapping fault in `launchd` and spawn an interactive shell
- [ ] Flash bootable USB image and verify UART boot logs on physical Pi 4B hardware
- [ ] Implement basic storage IOKit kext (eMMC2 SDHCI or PCIe VIA VL805 XHCI)
- [ ] Expose simple framebuffer console on VideoCore VI

---

## Disclaimer

**This repository does not contain or distribute any copyrighted binaries, kernelcaches, firmware, or proprietary assets belonging to Apple Inc.**

All source code and tooling in this repository are original works created for interoperability research and educational purposes. You must supply your own legitimately obtained macOS installation files from genuine Apple hardware.

macOS, XNU, and Darwin are trademarks of Apple Inc. Raspberry Pi is a trademark of Raspberry Pi Ltd.

---

## License

This project is licensed under the [MIT License](LICENSE).
