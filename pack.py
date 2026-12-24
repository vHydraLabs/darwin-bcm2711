#!/usr/bin/env python3
"""Build the Pi 4 boot set: EL2 monitor, translated kernel, stubs, device tree and boot-args.

  pack.py --kc KERNEL.img --dt DEVICETREE.bin --out build [--ramdisk RD --trustcache TC] [--run SECONDS]
"""
from __future__ import annotations
import argparse, os, shlex, struct, subprocess, sys, time
from pathlib import Path
HERE = Path(__file__).resolve().parent; sys.path.insert(0, str(HERE / "xlate"))
from appledt import DeviceTree
from nvram import NVRAMBootSpec, empty_bank

LINK_VA, KC_PA = 0xFFFFFE0007004000, 0x41004000          # equal modulo 32 MiB (XNU maps the kernel with L2 blocks)
PHYS_BASE = KC_PA - 0x100000; VIRT_BASE = LINK_VA - 0x100000
GUEST_PA = 0x40000000
HVCTAB_PA, SHADOW_PA, SHADOW_SIZE = 0x400000, 0x10000000, 0x08000000
VGIC_PA, IO_BASE = 0xFC800000, 0xFC000000
ENTRY_VA = 0xFFFFFE0007D82488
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
    for i in range(a.cpus):
        p = f"/device-tree/cpus/cpu{i}"
        for k in ("timebase-frequency", "clock-frequency", "fixed-frequency"): dt.set(p, k, q(freq))
        dt.set(p, "state", b"waiting\0" if i else b"running\0")
    io = "/device-tree/arm-io"
    dt.set(io, "ranges", q(0, IO_BASE, 0x100000000 - IO_BASE))
    dt.set(io + "/uart0", "reg", q(0xFE201000 - IO_BASE, 0x1000))
    dt.set(io + "/gic", "reg", q(VGIC_PA - IO_BASE, 0x10000, VGIC_PA + 0x100000 - IO_BASE, 0x80000))
    dt.set(io + "/pl031-rtc", "reg", q(VGIC_PA + 0x1F0000 - IO_BASE, 0x1000))
    for n in ("aes", "pcie", "gfx", "iosurface-mapper", "pl061-buttons", "pvpanic"): drop(f"{io}/{n}")
    return dt.serialize()

def main():
    ap = argparse.ArgumentParser(); A = ap.add_argument
    A("--kc", type=Path, required=True); A("--dt", type=Path, required=True); A("--out", type=Path, default=HERE / "build")
    A("--ramdisk", type=Path); A("--trustcache", type=Path); A("--cpus", type=int, default=1)
    A("--ram-top", type=lambda s: int(s, 0), default=0x80000000); A("--freq", type=int, default=62500000)
    A("--cmdline", default="debug=0x14e serial=3 -v -noprogress keepsyms=1 rd=md0")
    A("--qemu", default="qemu-system-aarch64"); A("--run", type=int, default=0); A("--qemu-args", default="")
    A("--reuse", action="store_true", help="keep the kernel translated by a previous run")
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
             MON_END=SHADOW_PA + SHADOW_SIZE, STUB_PA=stub_pa, STUB_VA=LINK_VA + kc, STUB_SIZE=st, VGIC_PA=VGIC_PA,
             KENTRY_PA=KC_PA + ENTRY_VA - LINK_VA, BOOTARGS_PA=ba_pa, BUILD_EPOCH=int(time.time()))
    (o / "layout.h").write_text("".join(f"#define {k} {v:#x}ULL\n" for k, v in d.items()))
    X = "aarch64-linux-gnu-"
    subprocess.run([X + "gcc", "-O2", "-Wall", "-Wextra", "-Wno-misleading-indentation", "-Wno-unused-parameter", "-ffreestanding", "-nostdlib", "-fno-stack-protector", "-fno-pic", "-no-pie",
                    "-mcpu=cortex-a72", "-mgeneral-regs-only", "-mno-outline-atomics", "-mstrict-align", "-fno-tree-loop-distribute-patterns", "-fno-omit-frame-pointer",
                    "-I", o, "-T", HERE / "el2/link.ld", "-Wl,--no-warn-rwx-segments,--build-id=none", *sorted((HERE / "el2").glob("*.[cS]")), "-o", o / "monitor.elf", "-lgcc"], check=True)
    subprocess.run([X + "objcopy", "-O", "binary", o / "monitor.elf", o / "monitor.img"], check=True)
    files += [(o / "kernel.img", KC_PA), (o / "stubs.bin", stub_pa), (o / "dt.bin", dt_pa), (o / "bootargs.bin", ba_pa), (o / "hvctab.bin", HVCTAB_PA)]
    (o / "loadmap.txt").write_text("".join(f"{pa:#x} {Path(f).name}\n" for f, pa in sorted(files, key=lambda t: t[1])))
    cmd = [a.qemu, "-M", "raspi4b", "-m", "2G", "-smp", "4", "-display", "none", "-serial", "stdio", "-monitor", "none", "-kernel", str(o / "monitor.img")]
    for f, pa in files: cmd += ["-device", f"loader,file={f},addr={pa:#x},force-raw=on"]
    cmd += a.qemu_args.split()
    (o / "qemu.cmd").write_text(shlex.join(cmd) + "\n")
    if a.run:
        try: subprocess.run(cmd, timeout=a.run, stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired: print(f"\n[pack] stopped after {a.run} s")

if __name__ == "__main__": main()
