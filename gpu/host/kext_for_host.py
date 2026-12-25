"""Copy the kernel driver's sources to a directory with what only runs on ARM or in a kernel (register access, cache
maintenance, delays, barriers, hypervisor calls) replaced by calls of test_kext.cpp. usage: MALUM_KEXT_DIR OUT"""
import pathlib
import re
import subprocess
import sys

kext, out = map(pathlib.Path, sys.argv[1:])
out.mkdir(parents=True, exist_ok=True)
subprocess.run([sys.executable, kext / "gen_vma2_kpi.py", "--synthetic", "--out-dir", out], check=True,
               stdout=subprocess.DEVNULL)
for f in [*kext.glob("*.h"), *kext.glob("*.hpp")]:
    (out / f.name).write_bytes(f.read_bytes())


def swap(text, *pairs):
    for old, new in pairs:
        if old not in text:
            sys.exit(f"kext_for_host.py: the driver no longer has {old!r}")
        text = text.replace(old, new)
    return text


host = """#include <stddef.h>
#include <stdint.h>
uint32_t host_rd32(const volatile uint8_t *at);
void host_wr32(volatile uint8_t *at, uint32_t value);
void host_clean(const void *at, size_t bytes);
void host_delay(uint32_t us);
int64_t host_hvc(uint64_t call, uint64_t a, uint64_t b);
"""
kpi = (kext / "vma2_kpi.hpp").read_text()
kpi = swap(kpi, ("#pragma once\n", "#pragma once\n" + host),
           ("*reinterpret_cast<const volatile uint32_t *>(base_ + off)", "host_rd32(base_ + off)"),
           ("*reinterpret_cast<volatile uint32_t *>(base_ + off) = val", "host_wr32(base_ + off, val)"),
           ("    (void)vaddr;\n    (void)len;\n", "    host_clean(vaddr, len);\n"),
           ("    if (us == 0u) return;\n", "    host_delay(us);\n"))
(out / "vma2_kpi.hpp").write_text(kpi)
driver = (kext / "v3d71_hw.cpp").read_text()
driver, n = re.subn(r"    register uint64_t x0 __asm__.*?return static_cast<int64_t>\(x0\);",
                    "    return host_hvc(0x77770008ULL, intid, enable);", driver, flags=re.S)
if n != 1:
    sys.exit("kext_for_host.py: el2_spi_relay_set has changed")
driver = re.sub(r'__asm__ volatile\("(yield|dsb sy)" ::: "memory"\)', "__atomic_thread_fence(__ATOMIC_SEQ_CST)", driver)
if "asm" in re.sub(r"/\*.*?\*/", "", driver, flags=re.S):
    sys.exit("kext_for_host.py: the driver has other assembly")
(out / "v3d71_hw.cpp").write_text(driver)
