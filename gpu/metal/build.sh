#!/bin/bash
# Build MalumV3DMetal.bundle for macOS 15 on Linux (malum-metal/build_malum_metal.py needs a Mac).
# usage: build.sh WORK [42|71]        after toolchain.sh, and ../host/build.sh WORK 42 for the fixed programs
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; work="$(cd "$1" && pwd)"; ver="${2:-42}"; mac="$work/mac"; malum="$work/malum"; mesa="$work/mesa"
root="$malum/malum-metal"; air="$malum/malum-air2v3d/runtime"; mb="$mac/build"; out="$mac/out$ver"; bin=/usr/lib/llvm-20/bin
mkdir -p "$out/obj" "$out/inc"; cd "$out"
cpu=$([ "$ver" = 42 ] && echo cortex-a72 || echo cortex-a76)
defs="$(python3 - "$mb/build.ninja" <<'PY'
import re, sys
text = open(sys.argv[1]).read()
rule = text[text.index("libbroadcom_compiler.a.p/nir_to_vir.c.o:"):]
args = re.search(r"^ ARGS = (.*)$", rule, re.M).group(1)
print(*(a for a in re.findall(r"-D\S+", args) if '"' not in a and "'" not in a))
PY
) -UDEBUG -DNDEBUG -DV3D_VERSION=$ver -DMALUM_GRAPHICS_DIAGNOSTICS=0 -D_DARWIN_C_SOURCE"
incs="-I$root/mesa/compat/include -I$air -I$root/v3d -I$root/compositor -I$mesa/include -I$mesa/src -I$mesa/src/broadcom -I$mesa/src/broadcom/cle
 -I$mesa/src/compiler/nir -I$mesa/src/gallium/include -I$mesa/src/mesa -I$mb/src -I$mb/src/broadcom -I$mb/src/broadcom/cle -I$mb/src/compiler -I$mb/src/compiler/nir"
flags="-mcpu=$cpu -O2 -Wall -Wno-unused-function -Wno-missing-field-initializers -Wno-gnu-variable-sized-type-not-at-end -fno-math-errno
 -fno-trapping-math -fno-common $defs $incs"
llvm="-I$mac/llvm/include -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -D__STDC_LIMIT_MACROS"
c() { echo "  $1"; "$mac/bin/clang" $flags -std=gnu11 "${@:3}" -c "$2" -o "obj/$1.o"; }
for f in device offline shader job iokit; do c mfv3d_$f "$root/v3d/mfv3d_$f.c"; done
c mfws "$root/compositor/mfws.c"; c mfcs "$air/mfcs.c"; c mfcs_zstd_stubs "$air/mfcs_zstd_stubs.c"
for f in air2nir air_stitch air_reflect; do c $f "$air/$f.c" $llvm; done
"$mac/bin/clang++" -mcpu=$cpu -O2 -std=c++17 -fno-rtti -fno-exceptions -DNDEBUG $llvm -c "$air/air2nir_passes.cpp" -o obj/air2nir_passes.o

# the plug-in itself uses headers and stubs of its own
python3 - "$root/build_malum_metal.py" <<'PY'
import sys
text = open(sys.argv[1]).read(); names = {}
exec(text[text.index("MATH_H ="):text.index("TBDS =")], names)
open("inc/math.h", "w").write(names["MATH_H"]); open("inc/stdio.h", "w").write("#pragma once\n")
open("inc/string.h", "w").write("""#pragma once
#include <stddef.h>
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int strcmp(const char *a, const char *b);
size_t strlen(const char *s);
""")
start = text.index("INFO_PLIST = f"); spec = {"NAME": "MalumV3DMetal", "PRINCIPAL": "MalumV3DMTLDevice", "IDENTIFIER": "com.malum.MalumV3DMetal"}
exec(text[start:text.index("INC =", start)], spec); open("Info.plist", "w").write(spec["INFO_PLIST"])
PY
# clang 18 does not know -fobjc-runtime=macosx-15.0's selector stubs, which Malum turns off anyway
clang -DV3D_VERSION=$ver -target arm64-apple-macos13.0 -mcpu=$cpu -x objective-c -nostdinc -Iinc -I"$root" -isystem "$(clang -print-resource-dir)/include" \
    -I"$root/freestanding" -I"$work/out$ver/generated" -I"$mb/src/broadcom/cle" -I"$mesa/src" -O2 -fno-stack-protector -fno-builtin \
    -DMALUM_GRAPHICS_DIAGNOSTICS=0 -fobjc-runtime=macosx-13.0 -fno-objc-arc -fobjc-weak -Wno-objc-method-access -Wno-pointer-sign \
    -I"$root/compositor" -I"$air" -c "$root/MalumV3DMetal.m" -o obj/device.o

libs=(); for l in broadcom/{compiler/libbroadcom_compiler,qpu/libbroadcom_qpu,libbroadcom-v71,libbroadcom-v42,cle/libbroadcom_cle,libv3d_neon} \
    compiler/{nir/libnir,libcompiler,spirv/libvtn} util/{libmesa_util,blake3/libblake3} c11/impl/libmesa_util_c11; do libs+=("$mb/src/$l.a"); done
for o in clif_clif_dump common_v3d_device_info common_v3d_debug common_v3d_util; do
    f="$mb/src/broadcom/libbroadcom_v3d.a.p/$o.c.o"; [ -f "$f" ] && libs+=("$f"); done
# -S: no paths of this computer; one exported name: dyld would merge C++'s weak symbols with the application's
"$bin/ld64.lld" -arch arm64 -platform_version macos 15.0 15.0 -fixup_chains -bundle -adhoc_codesign -S -dead_strip \
    -exported_symbol '_OBJC_CLASS_$_MalumV3DMTLDevice' -map link.map -syslibroot "$mac/sdk" obj/*.o "${libs[@]}" "$mac"/llvm/lib/libLLVM*.a \
    "$mac"/tbd/{Metal,IOSurface,IOKit,CoreFoundation,Foundation,libobjc,libc++,libexpat,libz,libSystem}.tbd -o device.arm64

# arm64e as Malum does it: the same code with arm64e's kind of pointer chains
clang++ -std=c++20 -O1 -idirafter "$mac/sdk/usr/include" -include "$here/linux.h" "$root/packaging/slice.cpp" -o prepare-slice
./prepare-slice device.arm64 device.arm64e
b=MalumV3DMetal.bundle; [ ! -d $b ] || rm -r $b
mkdir -p $b/Contents/{MacOS,Resources}; cp Info.plist $b/Contents/
"$bin/llvm-lipo" -create device.arm64 device.arm64e -output $b/Contents/MacOS/MalumV3DMetal; chmod 755 $b/Contents/MacOS/MalumV3DMetal
(cd "$root" && python3 -B -c "import sys, notices; sys.stdout.buffer.write(notices.runtime_notices())") > $b/Contents/Resources/THIRD_PARTY_NOTICES.txt
"$mac/rc/rcodesign" sign $b 2>&1 | tail -1
"$bin/llvm-lipo" -archs $b/Contents/MacOS/MalumV3DMetal; ls -l $b/Contents/MacOS
