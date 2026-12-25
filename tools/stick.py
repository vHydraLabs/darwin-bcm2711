#!/usr/bin/env python3
"""Put the boot partition and macOS's disk on a USB stick, the way the monitor reads it (el2/usb.c): partition 1, FAT32,
holds the boot files; partition 2, type 0xAF, holds the disk macOS sees (tools/disk.py).

  stick.py choose                     ask which USB stick to use; prints its name (macOS: disk4, Linux: /dev/sdb)
  stick.py size DISK                  its size in bytes
  stick.py room BOOT DISK             how many bytes the disk image may have on DISK
  sudo stick.py write BOOT IMAGE DISK [BYTES]  write the stick (if it is still BYTES long), then read it back to check it
  stick.py file BOOT IMAGE OUT        the same, into an image file for Raspberry Pi Imager

IMAGE is sparse. Only what was written into it is copied (and checked): what APFS never wrote it never reads, and the stick
need not be blank. A stick takes about as long as the data it gets, some 18 GB, instead of its whole size."""
import errno, json, os, plistlib, struct, subprocess, sys, time
MiB = 1 << 20

def say(*a): print(*a, file=sys.stderr, flush=True)
def stop(*a): say("\n".join(("ERROR:",) + a)); sys.exit(1)
def up(v, a): return (v + a - 1) // a * a
def plist(*cmd): return plistlib.loads(subprocess.run(cmd, check=True, stdout=subprocess.PIPE).stdout)
MAC = sys.platform == "darwin"

# --- which stick ----------------------------------------------------------------------------------------------------
def sticks():
    """[(name, bytes, description)] of the USB disks this computer may write: never an internal disk or a disk image."""
    out = []
    if MAC:
        boot = plist("diskutil", "info", "-plist", "/").get("ParentWholeDisk")
        for d in plist("diskutil", "list", "-plist", "external", "physical").get("WholeDisks", []):
            i = plist("diskutil", "info", "-plist", d)
            if d == boot or i.get("Internal") or i.get("VirtualOrPhysical") == "Virtual" or not i.get("WholeDisk"): continue
            if i.get("BusProtocol") != "USB" and not i.get("RemovableMediaOrExternalDevice", i.get("Ejectable")): continue
            out.append((d, i["TotalSize"], f'{i.get("MediaName", "").strip()} ({i.get("BusProtocol", "?")})'))
    else:
        for d in json.loads(subprocess.run(["lsblk", "-J", "-b", "-d", "-o", "NAME,SIZE,TRAN,RM,MODEL,TYPE"], check=True, stdout=subprocess.PIPE).stdout)["blockdevices"]:
            if d.get("type") == "disk" and d.get("tran") == "usb": out.append(("/dev/" + d["name"], int(d["size"]), (d.get("model") or "").strip()))
    return out

def size(disk):
    if MAC: return plist("diskutil", "info", "-plist", disk)["TotalSize"]
    with open(disk, "rb") as f: return f.seek(0, 2)

def choose():
    found = sticks()
    if not found: stop("No veo ningún pendrive USB. Conectalo (a un puerto USB del Mac) y volvé a correr el comando.")
    say("\nPendrives conectados:")
    for d, n, what in found: say(f"   {d:12}  {n / 1e9:6.1f} GB  {what}")
    if len(found) == 1: d = found[0][0]
    else:
        say("\n¿Cuál uso? Escribí el nombre (por ejemplo " + found[0][0] + ") y Enter:"); d = sys.stdin.readline().strip()
        if d.startswith("/dev/") and MAC: d = d[5:]
        if d not in [f[0] for f in found]: stop(f"{d!r} no está en la lista.")
    n, what = next((n, w) for f, n, w in found if f == d)
    if n < 30e9: stop(f"{d} tiene {n / 1e9:.0f} GB: hacen falta al menos 32 GB.")
    say(f"\nVoy a usar {d}: {what}, {n / 1e9:.1f} GB.\nSE VA A BORRAR TODO LO QUE TIENE. Para seguir, escribí BORRAR y Enter:")
    if sys.stdin.readline().strip() != "BORRAR": stop("No escribiste BORRAR: no toqué nada.")
    print(d)

# --- the layout --------------------------------------------------------------------------------------------------------
def p2_start(boot): return up(os.path.getsize(boot), MiB)

def room(boot, disk): return (size(disk) - p2_start(boot) - MiB) // MiB * MiB      # a spare MiB at the end

def mbr(boot, image):
    """pack.py's MBR, with partition 2 (0xAF) holding the image."""
    with open(boot, "rb") as f: m = bytearray(f.read(512))
    assert m[510:] == b"\x55\xaa" and m[450] == 0x0C, "not pack.py's SD image"
    a, n = p2_start(boot) // 512, os.path.getsize(image) // 512; assert a + n < 1 << 32 and m[462:478] == bytes(16)
    struct.pack_into("<BBBBBBBBII", m, 462, 0, 0xFE, 0xFF, 0xFF, 0xAF, 0xFE, 0xFF, 0xFF, a, n); return bytes(m)

def written(path):
    """The (offset, length) ranges of a sparse file that hold data."""
    out = []; n = os.path.getsize(path)
    with open(path, "rb") as f:
        fd = f.fileno(); at = 0
        try:
            while at < n:
                try: at = os.lseek(fd, at, os.SEEK_DATA)
                except OSError as e:
                    if e.errno == errno.ENXIO: break              # no data after at
                    raise
                end = os.lseek(fd, at, os.SEEK_HOLE); out.append((at, end - at)); at = end
        except (AttributeError, OSError): out = [(0, n)]          # this system cannot tell: copy all of it
    return out or [(0, n)]

def pieces(boot, image, total):
    """(target offset, source, source offset, length), in the order they are written: the image, the boot partition, last
    the MBR, so that nothing reads a half-written stick as ours."""
    p2 = p2_start(boot); n = os.path.getsize(image); out = []
    for at, l in written(image):
        for k in range(at, at + l, 64 * MiB): out.append((p2 + k, image, k, min(64 * MiB, at + l - k)))
    if total > p2 + n: out.append((p2 + n, None, 0, total - p2 - n))                  # old partition tables at the end
    out.append((512, boot, 512, os.path.getsize(boot) - 512))
    if p2 > os.path.getsize(boot): out.append((os.path.getsize(boot), None, 0, p2 - os.path.getsize(boot)))
    out.append((0, "mbr", 0, 512)); return out

def source(name, at, n, boot, image):
    if name is None: return bytes(n)
    if name == "mbr": return mbr(boot, image)
    with open(name, "rb") as f: f.seek(at); b = f.read(n)
    assert len(b) == n; return b

def copy(boot, image, out, total, fd):
    work = pieces(boot, image, total); todo = sum(p[3] for p in work); done = 0; t = time.time(); last = 0
    if total < p2_start(boot) + os.path.getsize(image): stop("no entra")
    for at, name, k, n in work:
        for o in range(0, n, 8 * MiB):
            m = min(8 * MiB, n - o); b = source(name, k + o, m, boot, image); os.pwrite(fd, b, at + o); done += m
            if time.time() - last > 5:
                last = time.time(); say(f"  {done / 1e9:5.1f} de {todo / 1e9:.1f} GB, {done / 1e6 / (last - t + 1e-9):.0f} MB/s")
    os.fsync(fd); say("Comprobando lo escrito...")
    if hasattr(os, "posix_fadvise"): os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)     # Linux: read the stick, not the cache
    for at, name, k, n in work:
        for o in range(0, n, 8 * MiB):
            m = min(8 * MiB, n - o)
            if os.pread(fd, m, at + o) != source(name, k + o, m, boot, image): stop(f"lo escrito en el byte {at + o} no coincide: el pendrive puede estar fallando.")
    say(f"Listo: {todo / 1e9:.1f} GB escritos y comprobados en {time.time() - t:.0f} s.")

def write(boot, image, disk, expect=None):
    if os.geteuid(): stop("hace falta sudo")
    if MAC: disk = disk[5:] if disk.startswith("/dev/") else disk
    if disk not in [d for d, n, w in sticks()]: stop(f"{disk} no es un pendrive USB conectado.")
    total = size(disk)
    if expect and total != int(expect): stop(f"{disk} ya no es el pendrive que elegiste (cambió de tamaño). No toqué nada: volvé a correr el comando.")
    say(f"Escribiendo en {disk} ({total / 1e9:.1f} GB). No lo desconectes.")
    if MAC: subprocess.run(["diskutil", "unmountDisk", "force", disk], check=True); raw = "/dev/r" + disk
    else:
        subprocess.run(["sh", "-c", f"umount {disk}?* 2>/dev/null; true"]); raw = disk
    fd = os.open(raw, os.O_RDWR)
    try: copy(boot, image, raw, total, fd)
    finally: os.close(fd)
    if MAC: subprocess.run(["diskutil", "eject", disk])
    else: subprocess.run(["sync"])

def to_file(boot, image, out):
    total = p2_start(boot) + os.path.getsize(image) + MiB
    with open(out, "w+b") as f:
        f.truncate(total); copy(boot, image, out, total, f.fileno())

def main():
    a = sys.argv[1:]
    if a == ["choose"]: choose()
    elif a[:1] == ["size"] and len(a) == 2: print(size(a[1]))
    elif a[:1] == ["room"] and len(a) == 3: print(room(a[1], a[2]))
    elif a[:1] == ["write"] and len(a) in (4, 5): write(*a[1:])
    elif a[:1] == ["file"] and len(a) == 4: to_file(*a[1:])
    else: sys.exit(__doc__)

if __name__ == "__main__": main()
