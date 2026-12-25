#!/bin/bash
# What a Linux computer needs to build the Metal plug-in for macOS 15 on arm64, without a Mac or Apple's SDK.
# usage: toolchain.sh WORK CACHE_DIR
#   WORK       as for ../fetch.sh, already run; the result goes to WORK/mac (about 700 MB)
#   CACHE_DIR  holds dyld_shared_cache_arm64e and .01 of the macOS to build for: the linker stubs come from it, so a
#              function that macOS does not have is a link error here
# Ubuntu 24.04: also lld-20 zstd curl
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; work="$(cd "$1" && pwd)"; cache="$(cd "$2" && pwd)"; mkdir -p "$work/mac"; cd "$work/mac"
conda() { # file sha256 folder patterns...
    local url="https://conda.anaconda.org/conda-forge/osx-arm64/$1" sum="$2" to="$3"; shift 3
    curl -fsSL -o part.conda "$url"; echo "$sum  part.conda" | sha256sum -c --quiet; mkdir -p "$to"
    python3 -I -c "import sys, zipfile
z = zipfile.ZipFile('part.conda'); sys.stdout.buffer.write(z.read(next(n for n in z.namelist() if n.startswith('pkg-'))))" |
        zstd -dc | tar x -C "$to" --wildcards "$@"
    rm part.conda
}
# LLVM's libraries for macOS, the version Malum uses, and libc++'s headers
[ -d llvm ] || conda llvmdev-23.1.7-hdfa3884_0.conda c1f3ec53b112053cee77500fea39b4db09495cdcdebe0ed3f5a415f8f4429c16 llvm \
    'include/*' 'lib/libLLVM*.a'
[ -d cxx ] || conda libcxx-devel-20.1.8-h6dc3340_1.conda a8b6c191e5b737e6b1dbb627ddfc7fc3fea251fda6bd0dad47f6b766e6d844d2 cxx 'include/*'
# the C library's headers (Apple's open source ones, as Zig ships them)
if [ ! -d sdk ]; then
    python3 -m pip download -q --no-deps -d . ziglang==0.17.1
    mkdir -p sdk/usr/include sdk/usr/lib
    python3 -I - <<'PY'
import glob, zipfile
from pathlib import Path
z, top = zipfile.ZipFile(glob.glob("ziglang-*.whl")[0]), "ziglang/lib/libc/include/any-darwin-any/"
for n in z.namelist():
    if n.startswith(top) and not n.endswith("/") and ".." not in n:
        to = Path("sdk/usr/include") / n[len(top):]
        to.parent.mkdir(parents=True, exist_ok=True); to.write_bytes(z.read(n))
PY
    rm ziglang-*.whl
    cp "$(find /usr/include -name zconf.h | head -1)" /usr/include/{zlib,expat,expat_external}.h sdk/usr/include/
    mkdir -p sdk/usr/include/IOKit; cp "$here/../host/include/IOKit/IOKitLib.h" sdk/usr/include/IOKit/
fi
python3 -B "$here/tbd.py" "$cache" tbd
for l in libSystem libc++ libexpat libz libobjc; do ln -sf "$PWD/tbd/$l.tbd" "sdk/usr/lib/$l.tbd"; done
if [ ! -x rc/rcodesign ]; then # signs without a Mac
    curl -fsSL -o r.tgz "https://github.com/indygreg/apple-platform-rs/releases/download/apple-codesign%2F0.29.0/apple-codesign-0.29.0-x86_64-unknown-linux-musl.tar.gz"
    echo "dbe85cedd8ee4217b64e9a0e4c2aef92ab8bcaaa41f20bde99781ff02e600002  r.tgz" | sha256sum -c --quiet
    mkdir -p rc; tar xzf r.tgz -C rc --strip-components=1; rm r.tgz
fi
mkdir -p bin
cat > bin/clang <<SH
#!/bin/bash
cxx=(); x=""; case "\$0" in *++) x=++; cxx=(-nostdinc++ -isystem $PWD/cxx/include/c++/v1);; esac
link=(-mlinker-version=600 -fuse-ld=/usr/lib/llvm-20/bin/ld64.lld)
for a in "\$@"; do case "\$a" in -c|-E|-S|-fsyntax-only) link=();; esac; done
exec clang\$x -target arm64-apple-macos15.0 -isysroot $PWD/sdk "\${cxx[@]}" "\${link[@]}" "\$@"
SH
cp bin/clang bin/clang++; chmod +x bin/clang bin/clang++
compat="$work/malum/malum-metal/mesa/compat/include"; bin=/usr/lib/llvm-20/bin
cat > cross.ini <<INI
[binaries]
c = '$PWD/bin/clang'
cpp = '$PWD/bin/clang++'
objc = '$PWD/bin/clang'
ar = '$bin/llvm-ar'
ranlib = '$bin/llvm-ranlib'
strip = '$bin/llvm-strip'
pkg-config = '/usr/bin/false'
[host_machine]
system = 'darwin'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
[built-in options]
c_args = ['-I$compat']
cpp_args = ['-I$compat']
INI
export PATH="$work/venv/bin:$PATH"
[ -f build/build.ninja ] || meson setup build ../mesa --cross-file cross.ini --wrap-mode=nodownload -Dbuildtype=release -Db_ndebug=true \
    -Dvulkan-drivers=broadcom -Dgallium-drivers= -Dllvm=disabled -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled \
    -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dvulkan-layers= -Dtools= -Dzstd=disabled -Dexpat=enabled \
    -Dxmlconfig=disabled -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled -Dbuild-tests=false -Dvideo-codecs= -Dperfetto=false
ninja -j"${JOBS:-3}" -C build src/broadcom/{libbroadcom_v3d,compiler/libbroadcom_compiler,qpu/libbroadcom_qpu,libbroadcom-v71,libbroadcom-v42}.a \
    src/broadcom/{cle/libbroadcom_cle,libv3d_neon}.a src/compiler/{nir/libnir,libcompiler,spirv/libvtn}.a \
    src/util/{libmesa_util,blake3/libblake3}.a src/c11/impl/libmesa_util_c11.a
echo "ready in $PWD"
