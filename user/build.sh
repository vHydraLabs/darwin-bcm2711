#!/bin/sh
# Build this folder's macOS programs on Linux with clang and LLD: build.sh OUT. No Apple SDK: stubs/ is written by hand.
set -e; cd "$(dirname "$0")"; mkdir -p "$1"; OUT=$(cd "$1" && pwd); LLD=$(command -v ld64.lld || true); T=$(mktemp -d)
[ "$LLD" ] || { ln -s "$(command -v lld)" "$T/ld64.lld"; LLD=$T/ld64.lld; }
clang -target arm64-apple-macos15.0 -mcpu=cortex-a72 -O2 -ffreestanding -fno-stack-protector -Wall -Wno-multichar -Wno-incompatible-library-redeclaration -c screen.c -o "$T/screen.o"
"$LLD" -arch arm64 -platform_version macos 15.0 15.0 -adhoc_codesign -o "$OUT/pi-screen" "$T/screen.o" stubs/*.tbd; rm -r "$T"
