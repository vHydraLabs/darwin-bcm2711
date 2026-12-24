#!/bin/bash
# Descarga lo necesario y crea la imagen de SD en build/malum-pi4-sd.img. Funciona en macOS y en Linux.
# Solo necesita python3 (3.9 o posterior) y curl; en Linux, además, el paquete liblzfse1.
set -e; cd "$(dirname "$0")"
python3 -c 'import sys; sys.exit(sys.version_info < (3, 9))' || { echo "Falta Python 3.9 o posterior. En un Mac: xcode-select --install"; exit 1; }
python3 tools/fetch.py downloads
python3 pack.py --kc downloads/kernel_raw.img --dt downloads/dt.bin --ramdisk downloads/ramdisk.bin --trustcache downloads/ramdisk.trustcache \
    --firmware downloads --sd build/malum-pi4-sd.img "$@"
echo; echo "Lista: $PWD/build/malum-pi4-sd.img"
