#!/bin/bash
# Record the scene of the boot test, for people who change it: scene.bin is in the repository.
# usage: build.sh WORK        after ../host/build.sh WORK 42
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; work="$(cd "$1" && pwd)"
malum="$work/malum"; mesa="$work/mesa"; mb="$work/mesa-build"; out="$work/out42"; run="$out/boot"; t="$malum/tests/graphics"
source "$out/flags"; mkdir -p "$run"; cd "$run"
export ASAN_OPTIONS=detect_leaks=0
san="-fsanitize=address,undefined -fno-sanitize=shift-base -fno-sanitize-recover=all"
clang -std=gnu11 -O1 -g -Wall -DV3D_VERSION=42 -D__fp16=_Float16 $san -I"$here/../host/include" -include "$here/../host/include/darwin_names.h" \
    -I"$out/generated" -I"$malum/malum-metal" -I"$malum/malum-metal/freestanding" -I"$malum/malum-kext" -I"$t" -I"$here" \
    -I"$mesa/src" -I"$mb/src/broadcom/cle" -c "$here/record.c" -o record.o
clang $CFLAGS $san -I"$t" "$t/renderer_check.c" record.o -o record "$out/lib/libmfv3d.a" "$out/lib/libdiagnostics.a" \
    "$out/lib/libmalum_mesa.a" $libs
./record "$here/scene.bin"
