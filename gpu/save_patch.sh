#!/bin/bash
# Write the changes made in WORK/malum back to patches/malum-v3d42.patch.
# usage: save_patch.sh WORK
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; cd "$1/malum"
git add -N .
mkdir -p "$here/patches"
# the packet header is Mesa's generated file: fetch.sh copies it from the build
git diff --no-color 093d8c5 -- . ':!malum-metal/v3d_packet_v42_pack.h' ':!malum-kext/v3d42.h' > "$here/patches/malum-v3d42.patch"
git diff --stat 093d8c5 | tail -1
