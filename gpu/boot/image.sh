#!/bin/bash
# Build gpu-test.img, the graphics test for a real Raspberry Pi 4. Needs aarch64-linux-gnu-gcc only.
# usage: image.sh [OUT.img]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; root="$(cd "$here/../.." && pwd)"; out="$(realpath -m "${1:-gpu-test.img}")"
work="$(mktemp -d)"; trap 'rm -r "$work"' EXIT
# as pack.py builds the monitor, for the memory layout of the prebuilt one
aarch64-linux-gnu-gcc -DGPU_TEST -O2 -Wall -Wextra -Wno-misleading-indentation -Wno-unused-parameter -ffreestanding -nostdlib \
    -fno-stack-protector -fno-pic -no-pie -mcpu=cortex-a72 -mgeneral-regs-only -mno-outline-atomics -mstrict-align \
    -fno-tree-loop-distribute-patterns -fno-omit-frame-pointer -I"$root/prebuilt" -I"$root/el2" -I"$here" -Wa,-I"$here" \
    -T "$root/el2/link.ld" -Wl,--no-warn-rwx-segments,--build-id=none "$root"/el2/*.[cS] "$here"/{el2.c,v3dtest.c,scene.S} \
    -o "$work/test.elf" -lgcc
aarch64-linux-gnu-objcopy -O binary "$work/test.elf" "$out"
ls -l "$out"
