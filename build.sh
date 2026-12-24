#!/bin/bash
# Descarga lo necesario y crea la imagen de SD: ./build.sh  ->  build/malum-pi4-sd.img
# Debian/Ubuntu (o WSL): sudo apt install gcc-aarch64-linux-gnu llvm python3-numpy liblzfse1 mtools curl
set -e; cd "$(dirname "$0")"
python3 tools/fetch.py downloads
python3 pack.py --kc downloads/kernel_raw.img --dt downloads/dt.bin --ramdisk downloads/ramdisk.bin --trustcache downloads/ramdisk.trustcache \
    --firmware downloads --sd build/malum-pi4-sd.img "$@"
ls -lh build/malum-pi4-sd.img
