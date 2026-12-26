#!/usr/bin/env python3
"""Build the Pi 4 boot set: EL2 monitor, translated kernel, stubs, device tree and boot-args.

  pack.py --kc KERNEL.img --dt DEVICETREE.bin --out build [--ramdisk RD --trustcache TC] [--run SECONDS]
"""
from __future__ import annotations
import argparse, os, shlex, shutil, struct, subprocess, sys, time, zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent; sys.path.insert(0, str(HERE / "xlate"))
from appledt import DeviceTree, Property
import fat32
from nvram import NVRAMBootSpec, empty_bank

LINK_VA, KC_PA = 0xFFFFFE0007004000, 0x41004000          # equal modulo 32 MiB (XNU maps the kernel with L2 blocks)
PHYS_BASE = KC_PA - 0x100000; VIRT_BASE = LINK_VA - 0x100000
GUEST_PA = 0x40000000
HVCTAB_PA, SHADOW_PA, SHADOW_SIZE = 0x400000, 0x10000000, 0x08000000
BUNDLE_PA, BUNDLE_END, BUNDLE_MAGIC = 0x20000000, 0x3B000000, 0x34345049504D4C4D
LOG_PA, SCRATCH_PA, USB_PA, CHUNK = 0x18000000, 0x18800000, 0x18A00000, 0x40000        # monitor memory between the shadow pool and the payload
VGIC_PA, IO_BASE, ECAM_PA = 0xFC800000, 0xC0000000, 0xC0000000            # virtual PCIe: ECAM, then 256 MB of memory space
ENTRY_VA = 0xFFFFFE0007D82488
CONFIG = """# macOS 15.6.1 on a Raspberry Pi 4 (2 GB or more)
arm_64bit=1
kernel=malum.img
kernel_address=0x80000
initramfs macos15.bin 0x20000000
device_tree=bcm2711-rpi-4-b.dtb
device_tree_address=0x1f000000
device_tree_end=0x1ff00000
enable_uart=1
uart_2ndstage=1
gpu_mem=64
disable_overscan=1
hdmi_force_hotplug=1
# 1080p at 60 Hz on both ports, also when the display does not say what it supports
hdmi_group:0=1
hdmi_mode:0=16
hdmi_group:1=1
hdmi_mode:1=16
"""
q = lambda *a: struct.pack(f"<{len(a)}Q", *a)
up = lambda v, a: (v + a - 1) & -a

def unwrap_im4p(b):
    if b[:1] != b"\x30": return b
    def tlv(p):
        n = b[p + 1]; p += 2
        if n & 0x80: k = n & 0x7F; n = int.from_bytes(b[p:p + k], "big"); p += k
        return p, n
    p, _ = tlv(0); out = []
    for _ in range(4): s, n = tlv(p); out.append(b[s:s + n]); p = s + n
    return out[3]

def device_tree(raw, a, mem_size, freq, rd, tc):
    dt = DeviceTree(raw); dt.resolve_placeholders(); C = "/device-tree/chosen"
    dt.set_u32("/device-tree", "clock-frequency", freq)
    dt.set("/device-tree", "platform-name", b"vma2macos\0")
    dt.put_u64(C, "dram-base", PHYS_BASE); dt.put_u64(C, "dram-size", mem_size)
    dt.put(C, "random-seed", os.urandom(256)); dt.put(C, "protected-data-access", bytes(4)); dt.put(C, "sepfw-load-at-boot", bytes(4))
    dt.put(C, "nvram-proxy-data", empty_bank(NVRAMBootSpec(format="chrp-v2", bank_size=0x4000, bank_count=1, common_end=0x2000)))
    for k, v in (("bank-size", 0x4000), ("bank-count", 1), ("current-bank", 0), ("total-size", 0x4000)): dt.put(C, "nvram-" + k, struct.pack("<I", v))
    dt.set("/device-tree/memory", "reg", q(PHYS_BASE, mem_size))
    if rd: dt.put(C + "/memory-map", "RAMDisk", q(*rd))
    if tc: dt.put(C + "/memory-map", "TrustCache", q(*tc))
    def drop(path):
        if path not in dt.nodes: return
        for c in list(dt.children.get(path, [])): drop(c)
        dt.children[path.rsplit("/", 1)[0]].remove(path); del dt.nodes[path]
    for i in range(a.cpus, 32): drop(f"/device-tree/cpus/cpu{i}")
    # With /product/util, AppleNVMe reports panic-log access and DumpPanic asks for an NVMe panic-log service no
    # driver publishes, then crashes on every launch (launchd restarts it every ~2 min). Without it, it carries on.
    drop("/device-tree/product/util")
    for i in range(a.cpus):
        p = f"/device-tree/cpus/cpu{i}"
        for k in ("timebase-frequency", "clock-frequency", "fixed-frequency"): dt.set(p, k, q(freq))
        dt.set(p, "state", b"waiting\0" if i else b"running\0")
    if a.disk:
        for k in ("boot-uuid", "apfs-preboot-uuid"): dt.put(C, k, a.disk.encode() + b"\0")
        dt.set_u32(C + "/asmb", "lp-sip1", 1); dt.put_u64(C + "/asmb", "lp-sip0", 0x2)     # like "csrutil authenticated-root disable" and "--without fs"
    io = "/device-tree/arm-io"
    dt.set(io, "ranges", q(0, IO_BASE, 0x100000000 - IO_BASE))
    dt.set(io + "/uart0", "reg", q(0xFE201000 - IO_BASE, 0x1000))
    dt.set(io + "/gic", "reg", q(VGIC_PA - IO_BASE, 0x10000, VGIC_PA + 0x100000 - IO_BASE, 0x80000, VGIC_PA + 0x1E0000 - IO_BASE, 0x10000))
    dt.set(io + "/pcie", "reg", q(ECAM_PA - IO_BASE, 0x10000000))
    dt.set(io + "/pcie", "ranges", struct.pack("<I", 0x02000000) + q(ECAM_PA + 0x10000000, ECAM_PA + 0x10000000 - IO_BASE, 0x10000000))
    dt.set(io + "/pl031-rtc", "reg", q(VGIC_PA + 0x1F0000 - IO_BASE, 0x1000))
    # Two clocks publish IORTC and the first to start wins: pl031-rtc reads the monitor's clock, avp-rtc a register
    # nothing backs, which gives about 0. When avp-rtc won (often on the Pi), macOS started on 1 January 1970, wrote every
    # file with that date, and lsd took the system's apps for changed and registered them all again at each boot.
    for n in ("aes", "avp-rtc", *(() if a.disk else ("pcie",)), "iosurface-mapper", "pl061-buttons", "pvpanic"): drop(f"{io}/{n}")
    # A virtual Mac's host fills in /vram; left empty, IOSurfaceRoot waits for its "vram" region without end and WindowServer's first
    # surface never comes back. Without the node, surfaces come from ordinary memory.
    drop("/device-tree/vram")
    # The Pi 4's GPU, V3D 4.2, for gpu/'s driver: hub and core registers, one interrupt (SPI 74, level) for both.
    gic = dt.get(io + "/gic", "AAPL,phandle"); v3d = io + "/v3d"
    if len(gic) == 4 and any(gic) and v3d not in dt.nodes:
        dt.nodes[v3d] = {"name": Property("name", b"v3d\0"), "compatible": Property("compatible", b"malum,pi4-v3d\0"),
                         "reg": Property("reg", q(0xFEC00000 - IO_BASE, 0x4000, 0xFEC04000 - IO_BASE, 0x4000)),
                         "interrupt-parent": Property("interrupt-parent", gic),
                         "interrupts": Property("interrupts", struct.pack("<II", 106, 1))}
        dt.children.setdefault(io, []).append(v3d); dt.children[v3d] = []
    return dt.serialize()

def write_bundle(files, out):
    """The file the firmware loads at BUNDLE_PA: two identical images (format: el2/board.c), so one bad block does no harm."""
    parts, table, body, checks = [], [], bytearray(), []; base = 0x10000
    def packed(d):
        z = zlib.compressobj(6, zlib.DEFLATED, -15); return z.compress(d) + z.flush()
    for f, pa in files:
        d = Path(f).read_bytes(); size = len(d); d += bytes(-len(d) % 4096); parts.append((pa, size, len(table)))
        checks += [(pa + a, n) for a, n in constant(pa, size, d)]
        raw = [d[i:i + CHUNK] for i in range(0, len(d), CHUNK)]
        with ThreadPoolExecutor() as ex:                 # zlib releases the GIL
            for r, z in zip(raw, ex.map(packed, raw)):
                table.append(struct.pack("<4I", (base + len(body)) // 16, len(z), zlib.crc32(z), zlib.crc32(r))); body += z + bytes(-len(z) % 16)
    t = b"".join(table); assert 4096 + len(t) <= base
    size = up(base + len(body), 1 << 20); assert BUNDLE_PA + 2 * size <= BUNDLE_END, "payload does not fit below the GPU's memory"
    h = bytearray(4096); v = q(BUNDLE_MAGIC, len(parts), int(time.time()), len(table), 4096, size, len(checks), 0, zlib.crc32(t), *[0] * 7, *(x for p in parts for x in p), *(x for c in checks for x in c))
    h[:len(v)] = v; h[56:64] = q(zlib.crc32(bytes(h)))
    image = (bytes(h) + t).ljust(base, b"\0") + body; image = image.ljust(size, b"\0")
    Path(out).write_bytes(image + image)

def constant(pa, size, d):
    """The byte ranges of a part that neither XNU nor the monitor may modify: kernel text, stubs, device tree."""
    if pa != KC_PA: return [(0, min(size, 0x200000))] if KC_PA < pa < KC_PA + 0x5000000 and size not in (0x1000,) and size < 0x1000000 else []   # stubs: gpu/kext's data from 0x200000 on
    p = 32
    for _ in range(struct.unpack_from("<I", d, 16)[0]):
        c, s = struct.unpack_from("<II", d, p)
        if c == 0x19 and d[p + 8:p + 24].rstrip(b"\0") == b"__TEXT_EXEC": return [struct.unpack_from("<2Q", d, p + 40)]
        p += s
    return []

def write_sd(o, fw, img):
    """A one-partition FAT32 SD card image, written directly: no mounting, no root, no extra tools."""
    (o / "config.txt").write_text(CONFIG)
    shutil.copyfile(o / "monitor.img", o / "malum.img")     # for copying onto an existing card
    (o / "LOG.TXT").write_bytes(b"malum-pi4 log\n".ljust(1 << 20, b"\n"))       # el2/usb.c fills it in
    files = {n: (fw / n).read_bytes() for n in ("start4.elf", "fixup4.dat", "bcm2711-rpi-4-b.dtb", "LICENCE.broadcom")}
    files.update({"config.txt": CONFIG.encode(), "malum.img": (o / "monitor.img").read_bytes(), "macos15.bin": (o / "macos15.bin").read_bytes(), "LOG.TXT": (o / "LOG.TXT").read_bytes()})
    size = up(sum(map(len, files.values())) + (48 << 20), 1 << 20); start = 1 << 20
    mbr = bytearray(512); struct.pack_into("<BBBBBBBBII", mbr, 446, 0x80, 0xFE, 0xFF, 0xFF, 0x0C, 0xFE, 0xFF, 0xFF, start // 512, size // 512); mbr[510:] = b"\x55\xaa"
    with open(img, "w+b") as h:
        h.write(mbr); h.truncate(start + size); fat32.write(h, start, size, files, label="MALUMPI4")

def main():
    ap = argparse.ArgumentParser(); A = ap.add_argument
    A("--kc", type=Path, required=True); A("--dt", type=Path, required=True); A("--out", type=Path, default=HERE / "build")
    A("--disk", metavar="UUID", help="boot from this APFS volume, on the second partition of the USB stick, instead of the ramdisk")
    A("--ramdisk", type=Path); A("--trustcache", type=Path); A("--cpus", type=int, default=1)
    A("--ram-top", type=lambda s: int(s, 0), default=0xC0000000); A("--freq", type=int, default=54000000)   # 2 GB for macOS, for a 4 GB Pi (--ram-top 0x80000000: 1 GB, for a 2 GB Pi)
    A("--cmdline", default="debug=0x14e serial=3 -v -noprogress keepsyms=1 rd=md0 dsptest=1")
    A("--qemu", default="qemu-system-aarch64"); A("--run", type=int, default=0); A("--qemu-args", default="")
    A("--reuse", action="store_true", help="keep the kernel translated by a previous run")
    A("--bundle", action="store_true", help="boot QEMU from the SD card payload instead of preloaded memory")
    A("--sd", type=Path, help="write an SD card image"); A("--firmware", type=Path, help="directory with start4.elf, fixup4.dat, the Pi 4 .dtb")
    a = ap.parse_args(); o = a.out; o.mkdir(parents=True, exist_ok=True)
    if not (a.reuse and (o / "kernel.img").exists()):
        subprocess.run([sys.executable, HERE / "xlate/xlate.py", a.kc, o], check=True)
    kc, st = (o / "kernel.img").stat().st_size, up((o / "stubs.bin").stat().st_size, 0x4000)
    stub_pa = KC_PA + kc; dt_pa = up(stub_pa + st, 0x10000); ba_pa = dt_pa + 0x40000; rd_pa = up(ba_pa + 0x4000, 0x100000)
    mem = (a.ram_top - PHYS_BASE) & ~0x3FFF; rd = tc = None; files = []; end = rd_pa
    if a.ramdisk:
        rd = (rd_pa, up(a.ramdisk.stat().st_size, 0x4000)); end = rd_pa + rd[1]; files.append((a.ramdisk, rd_pa))
    if a.trustcache:
        blob = struct.pack("<II", 1, 8) + unwrap_im4p(a.trustcache.read_bytes()); assert len(blob) <= 0x100000
        (o / "trustcache.bin").write_bytes(blob); tc = (PHYS_BASE, len(blob)); files.append((o / "trustcache.bin", PHYS_BASE))
    top = up(end, 0x400000)
    dtb = device_tree(a.dt.read_bytes(), a, mem, a.freq, rd, tc); assert len(dtb) <= 0x40000; (o / "dt.bin").write_bytes(dtb)
    ba = bytearray(0x1000); struct.pack_into("<HH", ba, 0, 2, 2); struct.pack_into("<4Q", ba, 8, VIRT_BASE, PHYS_BASE, mem, top)
    struct.pack_into("<QI", ba, 0x60, VIRT_BASE + dt_pa - PHYS_BASE, len(dtb)); c = a.cmdline.encode(); ba[0x6C:0x6C + len(c)] = c
    struct.pack_into("<Q", ba, 0x478, mem); (o / "bootargs.bin").write_bytes(ba)
    d = dict(GUEST_PA=GUEST_PA, GUEST_SIZE=a.ram_top - GUEST_PA, HVCTAB_PA=HVCTAB_PA, SHADOW_PA=SHADOW_PA, SHADOW_SIZE=SHADOW_SIZE,
             MON_END=SHADOW_PA + SHADOW_SIZE, STUB_PA=stub_pa, STUB_VA=LINK_VA + kc, STUB_SIZE=st, VGIC_PA=VGIC_PA, ECAM_PA=ECAM_PA,
             BUNDLE_PA=BUNDLE_PA, BUNDLE_END=BUNDLE_END, LOG_PA=LOG_PA, SCRATCH_PA=SCRATCH_PA, USB_PA=USB_PA, BUNDLE_MAGIC=BUNDLE_MAGIC, KENTRY_PA=KC_PA + ENTRY_VA - LINK_VA, BOOTARGS_PA=ba_pa)
    (o / "layout.h").write_text("".join(f"#define {k} {v:#x}ULL\n" for k, v in d.items()))
    X = "aarch64-linux-gnu-"; pre = HERE / "prebuilt"
    if not shutil.which(X + "gcc"):                      # no cross compiler (a Mac, for example): use the monitor built for this layout
        if (pre / "layout.h").read_text() != (o / "layout.h").read_text(): raise SystemExit("prebuilt/monitor.img does not fit these options; install aarch64-linux-gnu-gcc")
        shutil.copyfile(pre / "monitor.img", o / "monitor.img")
    else: subprocess.run([X + "gcc", "-O2", "-Wall", "-Wextra", "-Wno-misleading-indentation", "-Wno-unused-parameter", "-ffreestanding", "-nostdlib", "-fno-stack-protector", "-fno-pic", "-no-pie",
                    "-mcpu=cortex-a72", "-mgeneral-regs-only", "-mno-outline-atomics", "-mstrict-align", "-fno-tree-loop-distribute-patterns", "-fno-omit-frame-pointer",
                    "-I", o, "-T", HERE / "el2/link.ld", "-Wl,--no-warn-rwx-segments,--build-id=none", *sorted((HERE / "el2").glob("*.[cS]")), "-o", o / "monitor.elf", "-lgcc"], check=True)
    if shutil.which(X + "gcc"): subprocess.run([X + "objcopy", "-O", "binary", o / "monitor.elf", o / "monitor.img"], check=True)
    if os.environ.get("SAVE_PREBUILT"):
        for n in ("monitor.img", "layout.h"): shutil.copyfile(o / n, pre / n)
    table = (o / "hvctab.bin").read_bytes()[:4092]
    (o / "hvctab.bin").write_bytes(table.ljust(4092, b"\0") + struct.pack("<I", bool(a.disk)))     # the last word turns the virtual disk on
    files += [(o / "kernel.img", KC_PA), (o / "stubs.bin", stub_pa), (o / "dt.bin", dt_pa), (o / "bootargs.bin", ba_pa), (o / "hvctab.bin", HVCTAB_PA)]
    if a.sd or a.bundle: write_bundle(files, o / "macos15.bin")
    if a.sd: write_sd(o, a.firmware, a.sd)
    if a.bundle: files = [(o / "macos15.bin", BUNDLE_PA)]
    (o / "loadmap.txt").write_text("".join(f"{pa:#x} {Path(f).name}\n" for f, pa in sorted(files, key=lambda t: t[1])))
    cmd = [a.qemu, "-M", "raspi4b", "-m", "2G", "-smp", "4", "-global", f"cortex-a72-arm-cpu.cntfrq={a.freq}", "-display", "none", "-serial", "stdio", "-monitor", "none", "-kernel", str(o / "monitor.img")]
    for f, pa in files: cmd += ["-device", f"loader,file={f},addr={pa:#x},force-raw=on"]
    cmd += a.qemu_args.split()
    (o / "qemu.cmd").write_text(shlex.join(cmd) + "\n")
    if a.run:
        try: subprocess.run(cmd, timeout=a.run, stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired: print(f"\n[pack] stopped after {a.run} s")

if __name__ == "__main__": main()
