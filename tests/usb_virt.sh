#!/bin/bash
# usb_virt.sh QEMU OUTDIR: writes a log through each kind of connection and checks the file and every other sector of the image.
set -e; Q=$1; O=$2; H=$(cd "$(dirname "$0")/.." && pwd); mkdir -p "$O"
python3 - "$H" "$O" <<'P'
import sys; sys.path.insert(0, sys.argv[1] + "/xlate"); import fat32, struct
files = {"config.txt": b"x" * 900, "malum.img": bytes(range(256)) * 150, "LOG.TXT": b"malum-pi4 log\n".ljust(1 << 20, b"\n"), "other.bin": b"\xa5" * 3000000}
size, start = 80 << 20, 1 << 20
with open(sys.argv[2] + "/stick.img", "w+b") as h:
    m = bytearray(512); struct.pack_into("<BBBBBBBBII", m, 446, 0x80, 254, 255, 255, 12, 254, 255, 255, start // 512, size // 512); m[510:] = b"\x55\xaa"; h.write(m); h.truncate(start + size); fat32.write(h, start, size, files, label="T")
P
for len in 50000 1500000; do
aarch64-linux-gnu-gcc -DLOGLEN=$len -O2 -w -nostdlib -ffreestanding -mgeneral-regs-only -mstrict-align -fno-tree-loop-distribute-patterns -I"$H/build" -I"$H/el2" -static -no-pie -Wl,-Ttext-segment=0x40400000,-e,_start,--build-id=none "$H/tests/usb_virt.c" -o "$O/t$len.elf"; done
one() { # name, log length, devices...
    n=$1; l=$2; shift 2; cp --sparse=always "$O/stick.img" "$O/$n.img"
    timeout 50 "$Q" -M virt,highmem=off -cpu cortex-a72 -m 512 -nographic -monitor none -kernel "$O/t$l.elf" -drive if=none,id=d,format=raw,file="$O/$n.img" "$@" > "$O/$n.txt" 2>&1 || true
    python3 - "$O" "$n" "$l" <<'P'
import sys; o, n, l = sys.argv[1], sys.argv[2], int(sys.argv[3]); a = open(f"{o}/stick.img", "rb").read(); b = open(f"{o}/{n}.img", "rb").read()
p = a.index(b"malum-pi4 log\n"); size = 1 << 20; log = bytes(10 if i % 61 == 60 else 97 + (i // 61 + i) % 26 for i in range(l)); room = size - 25
head = b[p:p + 25]; ok_head = head[:14] == b"malum-pi4 log " and head[14:24].isdigit() and int(head[14:24]) >= 1766600000 and head[24:] == b"\n"
want = head + (log if l <= room else log[:room // 4] + log[room // 4 + l - room:]).ljust(room, b"\n")
t = open(f"{o}/{n}.txt").read(); print(f"{n:14}", "RESULT ok" in t, "log", ok_head and b[p:p + size] == want, "rest untouched", a[:p] == b[:p] and a[p + size:] == b[p + size:], "" if "RESULT ok" in t else t[-300:])
P
}
one usb3 50000 -device qemu-xhci,id=x -device usb-storage,drive=d,bus=x.0 & one long 1500000 -device qemu-xhci,id=x -device usb-storage,drive=d,bus=x.0 &
one usb2 50000 -device qemu-xhci,id=x,p3=0,p2=4 -device usb-kbd,bus=x.0 -device usb-storage,drive=d,bus=x.0 & wait
one hub 50000 -device qemu-xhci,id=x -device usb-hub,bus=x.0,port=1 -device usb-kbd,bus=x.0,port=1.1 -device usb-storage,drive=d,bus=x.0,port=1.3 &
one hubhub 50000 -device nec-usb-xhci,id=x -device usb-hub,bus=x.0,port=2 -device usb-hub,bus=x.0,port=2.4 -device usb-storage,drive=d,bus=x.0,port=2.4.2 &
one nothing 50000 -device qemu-xhci,id=x -device usb-kbd,bus=x.0 & wait
