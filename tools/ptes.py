#!/usr/bin/env python3
"""Compare XNU's 16K tables with the 4K shadow for the CPU's FAR_EL1 (or a VA): ptes.py GDBPORT [va]"""
import re, subprocess, sys
def gdb(cmds):
    a = ["gdb-multiarch", "-q", "-batch", "-ex", "set architecture aarch64", "-ex", f"target remote :{sys.argv[1]}"]
    for c in cmds: a += ["-ex", c]
    return subprocess.run(a, capture_output=True, text=True, timeout=20, errors="replace").stdout
o = gdb(["info registers pc FAR_EL1 ESR_EL1 TTBR1_EL1 TTBR0_EL1 TPIDR_EL1"]); print("\n".join(l for l in o.splitlines() if "0x" in l and " in " not in l))
R = {m[1]: int(m[2], 16) for m in re.finditer(r"^(\w+)\s+(0x\w+)", o, re.M)}
va = int(sys.argv[2], 16) if len(sys.argv) > 2 else R["FAR_EL1"]
def rd(pa):
    x = gdb(["maintenance packet Qqemu.PhyMemMode:1", f"x/1gx {pa:#x}", "maintenance packet Qqemu.PhyMemMode:0"]); return int(re.search(rf"{pa:#x}:\s*(0x\w+)", x)[1], 16)
def walk(t, sh, bits, name):
    v = va & (1 << 47) - 1
    while sh >= (12 if bits == 9 else 14):
        d = rd(t + (v >> sh & (1 << bits) - 1) * 8); print(f"  {name} shift {sh}: {d:#x}")
        if d & 3 != 3: return
        t = d & 0xFFFFFFFFF000; sh -= bits
print(f"va {va:#x}"); walk(int(open("build/ttbr1").read(), 16) if len(sys.argv) > 3 else 0x51004000, 36, 11, "guest "); walk(R["TTBR1_EL1"] & 0xFFFFFFFFF000, 39, 9, "shadow")
