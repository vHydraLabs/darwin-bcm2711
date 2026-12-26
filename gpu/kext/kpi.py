#!/usr/bin/env python3
"""The part of malum-kext/gen_vma2_kpi.py that the V3D driver needs, for macOS 15.6.1's vma2 kernel.
usage: kpi.py MALUM_DIR vma2.img OUT_DIR       writes vma2_kpi_addrs.ld and vma2_kpi_slots.hpp (keep them out of the repository)
The original resolves every device of a Raspberry Pi 5 and stops at the first name this older kernel does not have."""
import re, sys
from pathlib import Path

kext, image, out = Path(sys.argv[1]) / "malum-kext", Path(sys.argv[2]), Path(sys.argv[3])
sys.path.insert(0, str(kext)); sys.dont_write_bytecode = True
import gen_vma2_kpi as g

used, slots, seen, todo = set(), set(), set(), ["malum_v3d_service.cpp", "v3d71_hw.cpp"]
while todo:  # the driver's files, without the declarations everybody shares
    f = todo.pop()
    if f in seen or f.startswith("vma2_kpi") or not (kext / f).is_file(): continue
    seen.add(f); text = (kext / f).read_text()
    used |= set(re.findall(r"\bkpi_\w+", text)); todo += re.findall(r'#include "([^"]+)"', text)
    slots |= set(re.findall(r"\bk(?:Slot|VtableSlots)[A-Z]\w*", text))
slots |= set(re.findall(r"kpi::(k(?:Slot|VtableSlots)[A-Z]\w*)", (kext / "vma2_kpi.hpp").read_text()))  # its inline functions
syms, names = g.load_symbols(image); raw = image.read_bytes()
listed = dict(g.REQUIRED_KPIS)
lost = [u for u in sorted(used) if u in listed and listed[u] not in syms]
if lost: raise SystemExit("this kernel lacks " + ", ".join(listed[u] for u in lost))
out.mkdir(parents=True, exist_ok=True)
(out / "vma2_kpi_addrs.ld").write_text("".join(f"PROVIDE({u} = {syms[n]:#018x});\n" for u, n in listed.items() if n in syms)
                                       + f"PROVIDE(kpi_OSKext_sKextLock = {g.find_oskext_s_kext_lock(raw, syms):#018x});\n")
# the original's own expressions for the slots, evaluated with this kernel's tables
source = (kext / "gen_vma2_kpi.py").read_text(); main = source[source.index("    syms, addr2sym = load_symbols"):]
space = {**vars(g), "raw": raw, "syms": syms, "addr2sym": names}
for m in re.finditer(r'^    (vt_\w+) = (vtable_slots\(raw, syms\["(\w+)"\]\))', main, re.M):
    if m[3] in syms: space[m[1]] = eval(m[2], space)
lines = ["#pragma once", "#include <stdint.h>", "namespace malum::kpi {", "inline constexpr bool kMalumSyntheticKpiBuild = false;"]
for s in sorted(slots):
    m = re.search(r'\("%s", (.*?)\),\n(?=        [(#]|    \])' % s, main, re.S)
    if not m: continue  # not a slot of the kernel's
    v = eval(m[1].strip().rstrip(","), space); lines.append(f"inline constexpr uint32_t {s} = {v}u;"); print(f"{s} = {v}")
(out / "vma2_kpi_slots.hpp").write_text("\n".join(lines + ["}", ""]))
print(f"all {sum(u in listed for u in used)} addresses the driver uses are there; other drivers' that this kernel lacks: "
      + (" ".join(n for n in listed.values() if n not in syms) or "none"))
