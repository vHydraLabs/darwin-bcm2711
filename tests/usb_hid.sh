#!/bin/bash
# usb_hid.sh QEMU OUTDIR: el2/usb.c finds a keyboard and a mouse next to the stick (directly and behind a hub), and
# hands on what QEMU's monitor types and moves. Needs tests/usb_virt.sh's stick.img in OUTDIR (it makes one if missing).
set -e; Q=$1; O=$2; H=$(cd "$(dirname "$0")/.." && pwd); mkdir -p "$O"
[ -f "$O/stick.img" ] || bash "$H/tests/usb_virt.sh" "$Q" "$O" > /dev/null
aarch64-linux-gnu-gcc -DHID_TEST -DLOGLEN=50000 -O2 -w -nostdlib -ffreestanding -mgeneral-regs-only -mstrict-align -fno-tree-loop-distribute-patterns -I"$H/build" -I"$H/el2" -static -no-pie -Wl,-Ttext-segment=0x40400000,-e,_start,--build-id=none "$H/tests/usb_virt.c" -o "$O/hid.elf"
one() { # name, devices...
    n=$1; shift; cp --sparse=always "$O/stick.img" "$O/$n.img"; rm -f "$O/$n.m"
    timeout 60 "$Q" -M virt,highmem=off -cpu cortex-a72 -m 512 -nographic -monitor unix:"$O/$n.m",server,nowait -kernel "$O/hid.elf" -drive if=none,id=d,format=raw,file="$O/$n.img" "$@" > "$O/$n.txt" 2>&1 & p=$!
    for i in $(seq 150); do grep -q "HID ready" "$O/$n.txt" 2>/dev/null && break; sleep 0.2; done
    python3 - "$O/$n.m" <<'P'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); time.sleep(.3); s.recv(9999)
for c in ["sendkey a", "sendkey shift-b", "mouse_move 10 -5", "mouse_button 1", "mouse_button 0"]: s.send((c + "\n").encode()); time.sleep(.4)
P
    sleep 1; kill $p 2>/dev/null; wait $p 2>/dev/null || true
    python3 - "$O/$n.txt" "$n" <<'P'
import sys; t = open(sys.argv[1], errors="replace").read()
want = ["KBD 00 00 04", "KBD 02 00 05", "MOUSE 00 0a fb", "MOUSE 01 00 00", "RESULT ok", "[usb]   keyboard", "[usb]   mouse"]
miss = [w for w in want if w not in t]; print(f"{sys.argv[2]:8}", "ok" if not miss else "missing: " + ", ".join(miss))
P
}
one direct -device qemu-xhci,id=x -device usb-kbd,bus=x.0 -device usb-mouse,bus=x.0 -device usb-storage,drive=d,bus=x.0
one hub -device qemu-xhci,id=x -device usb-hub,bus=x.0,port=1 -device usb-kbd,bus=x.0,port=1.1 -device usb-mouse,bus=x.0,port=1.2 -device usb-storage,drive=d,bus=x.0,port=1.3
