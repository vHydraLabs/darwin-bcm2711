#!/bin/bash
# Get ProjectMalum and Mesa, port Malum to V3D 4.2 with patches/malum-v3d42.patch, and build Mesa's libraries.
# usage: fetch.sh WORK      then host/build.sh WORK 42, host/test.sh WORK 42 and host/test_kernel.sh WORK
# Ubuntu 24.04: clang ninja-build bison flex python3-venv libdrm-dev libexpat1-dev zlib1g-dev libssl-dev glslang-tools
# llvm-20-dev libzstd-dev libclang-rt-18-dev. About 1.5 GB.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; mkdir -p "$1"; work="$(cd "$1" && pwd)"; cd "$work"
if [ ! -d malum ]; then
    git clone https://github.com/Cam396/ProjectMalum malum
    git -C malum checkout -q -b pi4-v3d42 093d8c5
    git -C malum apply --whitespace=nowarn "$here/patches/malum-v3d42.patch"
fi
cp "$here/v3d42/v3d42.h" malum/malum-kext/
if [ ! -d mesa ]; then
    git clone -q --depth 1 --branch mesa-26.3.2 https://github.com/sailfishos-mirror/mesa mesa
    for p in render register-pressure byte-dot nan-clamp; do
        git -C mesa apply --whitespace=nowarn "$work/malum/malum-metal/mesa/patches/$p.patch"
    done
    cp malum/malum-metal/mesa/compat/include/pectin_packed_dot.h mesa/src/broadcom/compiler/
fi
[ -d venv ] || { python3 -m venv venv; venv/bin/pip -q install meson mako pyyaml packaging; }
export PATH="$work/venv/bin:$PATH" CC=clang CXX=clang++
# mesa-build is what Malum ships, without assertions; mesa-check has them and compiles the fixed programs
for b in mesa-build:true mesa-check:false; do
    [ -f "${b%:*}/build.ninja" ] || meson setup "${b%:*}" mesa --wrap-mode=nodownload -Dbuildtype=debugoptimized \
        -Db_ndebug="${b#*:}" -Dvulkan-drivers=broadcom -Dgallium-drivers= -Dllvm=disabled -Dplatforms= -Dglx=disabled \
        -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dvulkan-layers= -Dtools= \
        -Dzstd=disabled -Dexpat=enabled -Dxmlconfig=disabled -Dlibunwind=disabled -Dlmsensors=disabled \
        -Dvalgrind=disabled -Dbuild-tests=false -Dvideo-codecs= -Dperfetto=false
    ninja -j"${JOBS:-3}" -C "${b%:*}" src/broadcom/{libbroadcom_v3d,compiler/libbroadcom_compiler,qpu/libbroadcom_qpu}.a \
        src/broadcom/{libbroadcom-v71,libbroadcom-v42,cle/libbroadcom_cle}.a src/compiler/{nir/libnir,libcompiler,spirv/libvtn}.a \
        src/util/{libmesa_util,blake3/libblake3}.a src/c11/impl/libmesa_util_c11.a
done
cp mesa-build/src/broadcom/cle/v3d_packet_v42_pack.h malum/malum-metal/
echo "ready in $work"
