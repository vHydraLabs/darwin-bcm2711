#!/bin/bash
# Malum's V3D kernel driver for macOS 15.6.1 on the Pi 4, linked for the kernel's stub area (xlate/xlate.py places it).
# usage: gpu/kext/build.sh MALUM_DIR vma2_raw.img      MALUM_DIR: ProjectMalum with patches/malum-v3d42.patch (gpu/fetch.sh)
# Writes prebuilt/gpu.bin and prebuilt/gpu.json. They hold only code built here and the addresses of kernel functions.
#   0x000000 .. 0x080000 from GPU_VA: code and constants, read-only and executable (el2/mmu.c)
#   0x080000 .. 0x0c0000: data, writable and never executable
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; repo="$(cd "$here/../.." && pwd)"
malum="$(cd "$1" && pwd)"; image="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
out="${OUT:-$(mktemp -d)}"; mkdir -p "$out"; kext="$malum/malum-kext"
cp "$repo/gpu/v3d42/v3d42.h" "$kext/"
python3 "$here/kpi.py" "$malum" "$image" "$out" > "$out/kpi.log"
GPU_VA=0xfffffe000b990000; RW_VA=0xfffffe000ba10000        # STUB_VA + 0x180000 and + 0x200000 for kernel 24G90
FIND_BSD_ROOT=0xfffffe00085e19bc                             # IOFindBSDRoot, called once from bsd_init
flags=(--target=aarch64-none-elf -std=c++20 -ffreestanding -nostdinc++ -ffixed-x18 -fno-unroll-loops -nostdlib
       -ffunction-sections -fdata-sections -mcpu=cortex-a72 -mgeneral-regs-only -fno-omit-frame-pointer -mstrict-align
       -fno-pic -fno-pie -fno-exceptions -fno-rtti -fno-stack-protector -fno-threadsafe-statics -fno-use-cxa-atexit
       -fno-builtin -Wall -Wextra -O2 -DMALUM_V3D_VERSION=42 -I"$out" -I"$kext")
for f in "$kext/malum_v3d_service.cpp" "$kext/v3d71_hw.cpp" "$kext/osmetaclass_lock.cpp" "$here/pi4_glue.cpp"; do
    clang++ "${flags[@]}" -c "$f" -o "$out/$(basename "$f" .cpp).o" &
done
wait
cat > "$out/gpu.ld" <<EOF
ENTRY(gpu_before_find_bsd_root)
SECTIONS {
    . = $GPU_VA;
    .text : { *(.text.gpu_before_find_bsd_root) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) *(.data.rel.ro .data.rel.ro.*) }
    _rx_end = .;
    . = $RW_VA;
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.* COMMON) }
    _rw_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
PROVIDE(gpu_find_bsd_root_original = $FIND_BSD_ROOT);
INCLUDE vma2_kpi_addrs.ld
EOF
ld.lld -T "$out/gpu.ld" -L "$out" --gc-sections --no-undefined -e gpu_before_find_bsd_root "$out"/{malum_v3d_service,v3d71_hw,osmetaclass_lock,pi4_glue}.o -o "$out/gpu.elf"
llvm-objcopy -O binary "$out/gpu.elf" "$out/gpu.raw"
python3 - "$out" "$repo/prebuilt" "$GPU_VA" "$RW_VA" <<'EOF'
import json, subprocess, sys
out, pre, va, rw = sys.argv[1], sys.argv[2], int(sys.argv[3], 0), int(sys.argv[4], 0)
syms = {l.split()[2]: int(l.split()[0], 16) for l in subprocess.run(["llvm-nm", out + "/gpu.elf"], capture_output=True, text=True, check=True).stdout.splitlines() if len(l.split()) == 3}
rx, end = syms["_rx_end"] - va, syms["_rw_end"] - va
assert rx <= rw - va, f"code and constants: {rx:#x} bytes, room for {rw - va:#x}"
assert end - (rw - va) <= 0x40000, f"data: {end - (rw - va):#x} bytes, room for 0x40000"
blob = open(out + "/gpu.raw", "rb").read().ljust(end, b"\0")
open(pre + "/gpu.bin", "wb").write(blob)
info = {"va": va, "rw": rw - va, "size": len(blob), "entry": syms["gpu_before_find_bsd_root"] - va, "hook": 0xfffffe00082ca38c, "hook_was": 0x940c5d8c}
open(pre + "/gpu.json", "w").write(json.dumps(info) + "\n")
print(f"gpu.bin: {rx:#x} bytes of code and constants, {end - (rw - va):#x} of data")
EOF
