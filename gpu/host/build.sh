#!/bin/bash
# Build Malum's user-space V3D driver and AIR compiler on Linux, for one hardware version (default 42, the
# Raspberry Pi 4; 71 is the original, for comparison) and run its offline tests.
# usage: build.sh WORK [42|71]      WORK holds malum/, mesa/, mesa-build/ and mesa-check/ (see ../fetch.sh):
# mesa-build without assertions, as Malum ships it, and mesa-check with them, to compile the fixed programs
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
work="$(cd "$1" && pwd)"; ver="${2:-42}"
malum="$work/malum"; mesa="$work/mesa"; mb="$work/mesa-build"
out="$work/out$ver"; root="$malum/malum-metal"; air="$malum/malum-air2v3d/runtime"
llvm="${LLVM_CONFIG:-/usr/lib/llvm-20/bin/llvm-config}"
mkdir -p "$out"/{obj,lib,bin,generated}
jobs_max="${JOBS:-3}"

# the same HAVE_* defines Mesa itself was compiled with
defs="$(python3 - "$mb/build.ninja" <<'PY'
import re, sys
text = open(sys.argv[1]).read()
rule = text[text.index("libbroadcom_compiler.a.p/nir_to_vir.c.o:"):]
args = re.search(r"^ ARGS = (.*)$", rule, re.M).group(1)
print(*(a for a in re.findall(r"-D\S+", args) if '"' not in a and "'" not in a))
PY
) -UDEBUG -DNDEBUG -DV3D_VERSION=$ver -DMALUM_GRAPHICS_DIAGNOSTICS=0"
[ "$(uname -m)" = x86_64 ] && defs="$defs -D__fp16=_Float16"
incs="-I$here/include -include $here/include/darwin_names.h -I$air -I$root/v3d -I$root/compositor -I$mesa/include -I$mesa/src -I$mesa/src/broadcom
 -I$mesa/src/broadcom/compiler -I$mesa/src/broadcom/cle -I$mesa/src/compiler/nir -I$mesa/src/gallium/include -I$mesa/src/mesa -I$mb/src -I$mb/src/broadcom
 -I$mb/src/broadcom/cle -I$mb/src/compiler -I$mb/src/compiler/nir -I/usr/include/libdrm"
CF="-O2 -g -std=gnu11 -Wall -Wno-unused-function -Wno-missing-field-initializers
 -Wno-gnu-variable-sized-type-not-at-end -fno-math-errno -fno-trapping-math -fno-common $defs $incs"
CFLAGS="$(echo $CF)"
linc="$("$llvm" --includedir)"
older=""; [ -f "$linc/llvm/Analysis/EphemeralValuesCache.h" ] || older="-I$here/include/older-llvm"
libs="-lexpat -lz -lstdc++ -lm -lpthread"
combine() { # library, Mesa's build
local combined="$1" mb="$2" a o f
echo "create $combined" > "$out/ar.mri"
for a in broadcom/libbroadcom_v3d broadcom/compiler/libbroadcom_compiler broadcom/qpu/libbroadcom_qpu \
         broadcom/libbroadcom-v71 broadcom/libbroadcom-v42 broadcom/cle/libbroadcom_cle compiler/nir/libnir \
         compiler/libcompiler compiler/spirv/libvtn util/libmesa_util util/blake3/libblake3 \
         c11/impl/libmesa_util_c11; do
    case $a in broadcom/libbroadcom_v3d) ;; *) echo "addlib $mb/src/$a.a" >> "$out/ar.mri";; esac
done
for o in clif_clif_dump common_v3d_device_info common_v3d_debug common_v3d_util; do
    f="$mb/src/broadcom/libbroadcom_v3d.a.p/$o.c.o"; [ -f "$f" ] && echo "addmod $f" >> "$out/ar.mri"
done
echo -e "save\nend" >> "$out/ar.mri"
rm -f "$combined"; ar -M < "$out/ar.mri"
}
combine "$out/lib/libmalum_mesa.a" "$mb"
combine "$out/lib/libmesa_check.a" "$work/mesa-check"

clang++ ${CFLAGS/-std=gnu11/-std=gnu++20} -Wno-c++11-narrowing -Wno-c99-designator "$root/shaders/compile.cpp" \
    -o "$out/bin/compile-fixed" "$out/lib/libmesa_check.a" $libs
python3 -B "$root/shaders/link.py" "$out/bin/compile-fixed" "$out/generated/malum_programs.h" $ver

cc() { # output source flags...
    local o="$out/obj/$1.o" s="$2"; shift 2
    while [ "$(jobs -rp | wc -l)" -ge "$jobs_max" ]; do wait -n || exit 1; done
    clang $CFLAGS "$@" -c "$s" -o "$o" &
}
for f in device offline shader job iokit; do cc mfv3d_$f "$root/v3d/mfv3d_$f.c"; done
cc mfws "$root/compositor/mfws.c"
cc iokit_none "$here/iokit_none.c"
cc v3d_tiling "$mesa/src/broadcom/common/v3d_tiling.c"
cc air2nir "$air/air2nir.c" -I"$linc" -include "$here/include/llvm_older.h" -Wno-switch
cc air_stitch "$air/air_stitch.c" -I"$linc" -include "$here/include/llvm_older.h" -Wno-switch
cc air_reflect "$air/air_reflect.c" -I"$linc" -include "$here/include/llvm_older.h" -Wno-switch
cc mfcs "$air/mfcs.c"
cc mfcs_zstd_stubs "$air/mfcs_zstd_stubs.c"
# LLVM's own flags: C++17, no RTTI, no exceptions
clang++ -O2 -g -std=c++17 -fno-rtti -fno-exceptions -DNDEBUG -D_GNU_SOURCE -D__STDC_CONSTANT_MACROS \
    -D__STDC_FORMAT_MACROS -D__STDC_LIMIT_MACROS $older -I"$linc" -c "$air/air2nir_passes.cpp" -o "$out/obj/air2nir_passes.o"
cc diag_decoder "$mesa/src/broadcom/cle/v3d_decoder.c" -include "$malum/tests/graphics/clif_output.h" -DWITH_LIBEXPAT
cc diag_clif "$mesa/src/broadcom/clif/clif_dump.c" -include "$malum/tests/graphics/clif_output.h" -DWITH_LIBEXPAT
for v in 42 71; do
    cc diag_dump$v "$mesa/src/broadcom/clif/v3dx_dump.c" -UV3D_VERSION -DV3D_VERSION=$v \
        -include "$malum/tests/graphics/clif_output.h" -DWITH_LIBEXPAT
done
cc diag_validation "$malum/tests/graphics/command_decoder.c" -I"$malum/tests/graphics"
for p in $(jobs -p); do wait "$p"; done
cd "$out/obj"
rm -f "$out"/lib/lib{mfv3d,air2nir,diagnostics}.a
ar rcs "$out/lib/libmfv3d.a" mfv3d_{device,offline,shader,job,iokit}.o mfws.o iokit_none.o v3d_tiling.o
ar rcs "$out/lib/libair2nir.a" air2nir.o air2nir_passes.o mfcs.o air_stitch.o air_reflect.o
ar rcs "$out/lib/libdiagnostics.a" diag_*.o
{ echo "CFLAGS='$CFLAGS'"; echo "libs='$libs'"; echo "linc='$linc'"
  echo "llvm_libs='-L$("$llvm" --libdir) $("$llvm" --link-static --libs core bitreader ipo instcombine scalaropts transformutils analysis target | tr '\n' ' ') $("$llvm" --link-static --system-libs | tr '\n' ' ')'"
  echo "llvm_bin='$("$llvm" --bindir)'"; } > "$out/flags"
echo "built for V3D $ver in $out"
