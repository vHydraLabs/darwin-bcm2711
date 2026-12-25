#!/bin/bash
# The code that runs without Metal: v3d42.h, the boot test and Malum's kernel driver, on a model of V3D 4.2.
# usage: test_kernel.sh WORK        after build.sh WORK 42
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; work="$(cd "$1" && pwd)"
malum="$work/malum"; mesa="$work/mesa"; mb="$work/mesa-build"; out="$work/out42"; run="$out/kernel"
source "$out/flags"; mkdir -p "$run"; cd "$run"
export ASAN_OPTIONS=detect_leaks=0
san="-fsanitize=address,undefined -fno-sanitize=shift-base -fno-sanitize-recover=all" # Mesa's unpack shifts bytes into the sign bit
clang $CFLAGS $san -Wextra -Wno-unused-parameter -Wno-sign-compare -c "$here/../model/v3d42_model.c" -o model.o
clang -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -DV3D_VERSION=42 -D__fp16=_Float16 $san -I"$here/include" \
    -include "$here/include/darwin_names.h" -I"$out/generated" -I"$malum/malum-metal" -I"$malum/malum-metal/freestanding" \
    -I"$mesa/src" -I"$mb/src/broadcom/cle" -c "$here/test_v3d42.c" -o test_v3d42.o
clang $san test_v3d42.o model.o -o test_v3d42 "$out/lib/libmfv3d.a" "$out/lib/libmalum_mesa.a" $libs
./test_v3d42
