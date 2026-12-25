#!/bin/bash
# Run Malum's offline graphics tests (its tests/graphics.sh) on Linux against what build.sh made.
# usage: test.sh WORK [42|71] [test names...]
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
work="$(cd "$1" && pwd)"; ver="${2:-42}"; shift; shift || true
malum="$work/malum"; mesa="$work/mesa"; mb="$work/mesa-build"; out="$work/out$ver"
t="$malum/tests/graphics"; run="$out/tests"
source "$out/flags"
mkdir -p "$run/out/test"; cd "$run"
want=("$@"); pass=0; failed=(); all=()
wanted() { [ ${#want[@]} -eq 0 ] && return 0; local w; for w in "${want[@]}"; do [ "$w" = "$1" ] && return 0; done; return 1; }
check() { # name command...: several at a time, each with its own log and result file
    while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-3}" ]; do wait -n; done
    ( n="$1"; shift; if "$@" > "$n.log" 2>&1; then echo ok > "$n.result"; else echo FAIL > "$n.result"; fi ) &
    all+=("$1")
}
san="-fsanitize=address,undefined -fno-sanitize=shift-base -fno-sanitize-recover=all" # Mesa's unpack shifts bytes into the sign bit
f16=""; [ "$(uname -m)" = x86_64 ] && f16="-D__fp16=_Float16"
export ASAN_OPTIONS=detect_leaks=0 # as on macOS

# the freestanding fixed renderer: headers only
fixed() {
    local own=""; [ "$1" = diagnostics ] && own=-DMALUM_TEST_OWN_PROGNAME
    clang $own -std=gnu11 -O2 -Wall -DV3D_VERSION=$ver $f16 -fsanitize=undefined,address -I"$here/include" \
        -include "$here/include/darwin_names.h" -I"$out/generated" -I"$malum/malum-metal" \
        -I"$malum/malum-metal/freestanding" -I"$mesa/src" -I"$mb/src/broadcom/cle" "$t/test_$1.c" -o "$1" \
        -lm -lcrypto -lpthread && "./$1"
}
for n in probe packets geometry texture_access transfer mirror_range integral vblur_window display damage draw pixels blend \
         fragment_inputs image_inputs blit layers resources raster arguments desktop diagnostics; do
    wanted $n && check $n fixed $n
done
# the fixed renderer's control lists through the decoder
renderer() {
    clang -std=gnu11 -O1 -g -Wall -DV3D_VERSION=$ver $f16 $san -I"$here/include" -include "$here/include/darwin_names.h" \
        -I"$out/generated" -I"$malum/malum-metal" -I"$malum/malum-metal/freestanding" -I"$mesa/src" -I"$mb/src/broadcom/cle" \
        -c "$t/test_renderer.c" -o renderer.o &&
    clang $CFLAGS $san -I"$t" "$t/renderer_check.c" renderer.o -o renderer "$out/lib/libmfv3d.a" "$out/lib/libdiagnostics.a" \
        "$out/lib/libmalum_mesa.a" $libs && ./renderer
}
wanted renderer && check renderer renderer
# the driver, without and with the AIR compiler
driver() {
    clang $CFLAGS $san -I"$t" "$t/test_$1.c" -o "$1" "$out/lib/libair2nir.a" "$out/lib/libmfv3d.a" "$out/lib/libdiagnostics.a" \
        "$out/lib/libmalum_mesa.a" $llvm_libs $libs && "./$1" "${@:2}"
}
for n in mip_cache depth_stencil async_pass queue register_intervals byte_dot v3d71_cl merge icon_mips; do
    wanted $n && check $n driver $n
done
for f in "$t"/air-unit/*.ll; do "$llvm_bin/llvm-as" "$f" -o "$(basename "$f" .ll).bc" || true; done
unordered() { clang $CFLAGS -I"$linc" -include "$here/include/llvm_older.h" -Wno-switch "$t/test_unordered.c" "$out/obj/air2nir_passes.o" -o unordered \
    "$out/lib/libmfv3d.a" "$out/lib/libmalum_mesa.a" $llvm_libs $libs && ./unordered; }
wanted unordered && check unordered unordered
for n in clip varyings config indirect occlusion targets mirror_bounds kernel_values partial_groups fb_fetch self_read; do
    wanted $n && check $n driver $n
done
mfws() { local c; c="$(mktemp -d ./cache.XXXX)"; driver mfws --cold "$c" && ./mfws --warm "$c"; local r=$?; rm -rf "$c"; return $r; }
wanted mfws && check mfws mfws
wait
for n in "${all[@]}"; do
    if [ "$(cat "$n.result")" = ok ]; then pass=$((pass + 1)); echo "ok    $n"
    else failed+=("$n"); echo "FAIL  $n: $(grep -m1 -iE 'error|assert|fail|invalid|signal' "$n.log" | cut -c1-220)"; fi
done
echo "V3D $ver: $pass passed, ${#failed[@]} failed ${failed[*]:-}"
[ ${#failed[@]} -eq 0 ]
