#!/usr/bin/env python3
"""The disk that the whole of macOS 15.6.1 boots from: the second partition of the USB stick (see el2/usb.c, el2/vdisk.c).

  disk.py fetch DIR                       download and decrypt Apple's System and SystemOS cryptex images, and their trust
                                          caches, into DIR (about 18 GB; as yourself, not root)
  disk.py fetch-lean DIR                  the same without the System image, which `image` then takes straight from Apple
                                          (about 6 GB): for a Mac with little room
  sudo disk.py image DIR IMAGE BYTES      build IMAGE, the disk macOS sees, BYTES long (a sparse file; on a Mac only)
  disk.py uuid [IMAGE]                    the System volume's UUID, for pack.py --disk (of IMAGE, or the one image makes)

IMAGE is a GPT disk with three APFS containers: Apple's System container (Macintosh HD), then an iSC container
(iSCPreboot, xART, Hardware) and a Recovery container. The first holds the System volume, Data, in one volume group with
it, and Preboot. This is the disk that reached the login screen in QEMU; `image` repeats each change that was made there
with Linux tools, on a Mac:

  - System: the SystemOS cryptex copied to /System/Cryptexes/OS (where Apple has a link to Preboot), uncompressed and without
    Intel and Rosetta files; /System/Library/dyld and /System/DriverKit/System/Library/dyld link to it; cc_fips_test, the
    self test of the crypto library, which fails on translated code, is a link to /usr/bin/true; some big folders a Pi does
    not use are emptied (TRIM).
  - Data: Apple's template, an administrator `pi` (password `raspberry`) who logs in by himself, tools/light.py.
  - Preboot: Cryptexes/OS, a link to /System/Cryptexes/OS.

Why the Mac's own tools, and not Python, for the volumes: changing files in APFS needs a writer for its B-trees, space
manager and checkpoints, and the Linux driver that did it here calls its write support experimental. macOS writes APFS
itself (hdiutil, diskutil, ditto), which is what ProjectMalum's installer does for its own macOS disks. Python does only
what macOS will not: the partition table, the two small containers (from TEMPLATES), the volume group and a final check.
SIP does not stop root from changing files on a disk image that is not the running system."""
import base64, fnmatch, hashlib, os, plistlib, re, shutil, struct, subprocess, sys, tempfile, time, uuid, zlib
from pathlib import Path
HERE = Path(__file__).resolve().parent; sys.path.insert(0, str(HERE))
B, MiB = 4096, 1 << 20

# The two encrypted images and their trust caches; sizes and SHA-256 of the decrypted images, as they came out on Linux
# (tools/system.py) on 2026-12-24. The decrypted images are Apple's: never commit or share them.
IMAGES = {"system.img": ("043-18152-097.dmg.aea", 11733565440, "61103cd83761121f6b1ad0e8f572aca6814758e7653bcabe6120ee313bb2d538"),
          "cryptex.img": ("043-18205-098.dmg.aea", 5968494592, "13d1435efddeed39d9119779587dfbaac67b114a65e2a071dab2f63957587d04")}
TRUST = {"system.trustcache": ("Firmware/043-18152-097.dmg.aea.trustcache", "6831587c9c2244c1dc43674830b63871068becad13ab854820d6c3155bf6ba78"),
         "cryptex.trustcache": ("Firmware/043-18205-098.dmg.aea.trustcache", "1d9130ced83916d6b856c48d83462d26c4008387c805898a3a5c46597741365e"),
         "appos.trustcache": ("Firmware/022-19136-098.dmg.aea.trustcache", "995893f8b6b26d683e8f31b2ffc6ee18baeed549c9ec061d7d0b9965095688e0")}
BUILD = "24G90"
SYSTEM_UUID = "0F89B32F-C313-4D5A-B17E-25C76F7C1CD6"            # Apple's System volume in this image
# Emptied on System: Siri's plug-ins, old kernels and kernel collections (the Pi's kernel comes from the boot partition),
# language data, video wallpapers, the media-analysis models and the assets Data would get from its template.
TRIM = ("System/Library/LinguisticData", "System/Library/KernelCollections", "System/Library/Kernels", "System/Library/Assistant/FlowDelegatePlugins",
        "System/Library/Desktop Pictures/.wallpapers", "System/Library/PrivateFrameworks/MediaAnalysis.framework/Versions/A/Resources",
        "System/Library/Templates/Data/System/Library/AssetsV2")
CRYPTEX_SKIP = ("*cache_x86_64*", "aot_shared*")                  # Intel and Rosetta caches, at any depth
CRYPTEX_SKIP_DIRS = ("System/Library/Extensions",)                # Intel and AMD graphics drivers
LINKS = {"System/Library/dyld": "../../System/Cryptexes/OS/System/Library/dyld",
         "System/DriverKit/System/Library/dyld": "../../../../System/Volumes/Preboot/Cryptexes/OS/System/DriverKit/System/Library/dyld"}
ACCOUNT = ("pi", "raspberry")
# Apple's applications: only System Settings, Launchpad and Terminal stay (Finder is in CoreServices, Safari in its cryptex).
# Fewer applications is also less work for lsd, which indexes every one at start.
APPS_KEEP = {"System Settings.app", "Launchpad.app", "Utilities"}
UTILITIES_KEEP = {"Terminal.app"}

# GPT partitions after Macintosh HD: (type, name, template). The templates are the containers mkapfs (linux-apfs/apfsprogs)
# made for the QEMU disk, with the volume roles set by tools/apfsvol.py: empty volumes, no files, nothing of Apple's. Only
# their non-zero blocks are kept: zlib of (block number, 4096 bytes)..., in base64.
APFS_TYPE = "7C3457EF-0000-11AA-AA11-00306543ECAC"
TEMPLATES = (
    ("69646961-6700-11AA-AA11-00306543ECAC", "iBootSystemContainer", 524288,          # xART, iSCPreboot, Hardware
     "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"),
    ("52637672-7900-11AA-AA11-00306543ECAC", "RecoveryOSContainer", 262144,             # Recovery
     "eNrt3V9oW1UcwPHfzb1JM5sut1K1Kqx9mLg+uHXYl4JIVnQqiLZW2JCia7psFJ2dMQyLpWYqw4cJpT4MfNEHJwiDOYSJm2JBLeJAQR8corWwgQgOxD/T2cH1ntw/OblLllWda7LvZ6QnzTn33+k2+vvdc84VEZl/MXn8m/c3Zw3xaGVRlQ9sHR4QW72zpJqYX77QcfDwd0N3mc9vPHbvWwePrN1uVdZ3uK9Fs7z/67Ttrci+LO1wv5v++ViVx4xVPx0A+M8Y7n9ESboBAAAATfP7rcjUt5/cufBl/95oDiAlkgm+V+F2u58T8PIB2j6sypg+XqNdENNfX47ji6uqtLP8djfUaRf323XyYwQAAAAAoC51P51xAABQHeMAAAAA0ExUHN5uvvPcfT/eH8bYQYwe3Pc36v6OfOlm0vQ5AAAAAABXghqXP7dv4JGjn+26RSI5gIox/e67abdYKlV6DZORHMDJJe+GfdFY3jm8VKW9OuTN2v7V944/HiBd5/6/FamvdTrxSLvCP+xDQ9Iy6B5kq/vaZlx4PMeJien2WVwS0uL22iq5RlolJW2y2t3ScWzGMwAAAAAA/gdqzv36VGJ2+vstC1YkBxDMw28JW2fcj7a1OY6Ka+k7AAAAAABWgpT6Ynv3z5NSLgNBnK/W09uQTMxOndqyECcHAAAAAABA0+YA1Hp7v96x6KSPd2XCtff8ulbtuQB+TkAlATJnTfoXAAAAAIBGo+L57i8Ss5PWzjVnIzkAFe+3ijcOwPtszrBlThsHYNOBDSwWGfcBAAAAAGggbkj+hxm+DccB6K/o8/9Ue/ONvtzh9YfGozFhm19uGhwe8HMCFerFjvFImdC2i0l5XMGf/jmb/vH9pQXlvFnzMv+VdR/c9MrLGzKP7X14/6O5Zxamo9ez6/HR3Tue7s5OdudGd+Ty3euy/WN9Y9m+Hr/+l083H7l76LdOYueV4aHc2MSeXH7yar1+9c+EZSUBAAAAXAoVf9s9i86Zz7vCWDw6FyAQxOznmAsAAAAAAEDDUfH85IeJ2Rs7dq45x1yAq4rJXAAAAAAAaFxuSP7XMucCqPYfDz356rGR7O3mhc8FkNWijzUuSr+c0nIAnXKt+6dT2mWtW/ZIUmbkCdnolpZRuOyX65/nTGr/m4d258f3jBZyt20fz4efx08/dTQ/MVEIJjH0+n3Ty98UAAAAAGgaQQwbDFl/z7ynNH+7VumGthd1ZpO+b1usWEr0mDMaNytfG96+a5XLO6YbU8fiUopntWNM+fuywivdJ8EnmTAR4FHPACxIed5wcL5q7v3bt84P//zRgZGlKuMA0lo/Sumku9M8GxAAAAAAgJVjMJIDiArifLXu3rtd88M/nDgwcr5KDsAmBwAAAAAAQFPkABxTj/EBAAAAAECzSlvqnv4V9VrpK4kIAAAAAAAuK9sSefBE/KfXe09/ZUfWBGzRng2YlCrrxxdFTj7r5RH07cK1Dora+4rtjYvXF+vUBysi1Ny+Tn0w8qHm9tXrAQAAAABoZH8DJnCIlw=="))
TAIL = 34 * 512                                                   # backup GPT: 32 sectors of entries and the header

def say(*a): print(*a, flush=True)
def stop(*a): sys.exit("\n".join(("ERROR:",) + a))

u16 = lambda b, o: struct.unpack_from("<H", b, o)[0]
u32 = lambda b, o: struct.unpack_from("<I", b, o)[0]
u64 = lambda b, o: struct.unpack_from("<Q", b, o)[0]

# --- download and decrypt -------------------------------------------------------------------------------------------
def download(url, start, size, out):
    """Bytes start .. start+size-1 of url into out, going on from where an earlier attempt stopped."""
    for attempt in range(30):
        have = out.stat().st_size if out.exists() else 0
        if have == size: return
        if have > size: out.unlink(); continue
        with open(out, "ab") as f:
            r = subprocess.run(["curl", "-f", "-#", "--retry", "5", "-r", f"{start + have}-{start + size - 1}", url], stdout=f)
        if r.returncode: say(f"  la descarga se cortó ({r.returncode}); sigo desde donde quedó..."); time.sleep(min(60, 2 ** attempt))
    stop("no se pudo descargar " + out.name + ". Revisá la conexión a internet y volvé a correr el mismo comando: sigue desde donde quedó.")

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(8 * MiB), b""): h.update(b)
    return h.hexdigest()

def where(member):
    """(start, size) of an image's encrypted bytes in the IPSW."""
    import fetch as F
    m, csz, off = F.directory()[member]; assert m == 0, "stored, not compressed"
    h = F.rng(off, off + 29); return off + 30 + u16(h, 26) + u16(h, 28), csz

def decrypting(member):
    """Apple's image, downloaded and decrypted on the way, as a pipe: nothing is kept but what reads it (Mac only). Gives
    (decrypted stream, wait), wait() being 0 when both curl and aea ended well. A cut connection means starting over."""
    import fetch as F, aeakey
    start, csz = where(member); k = aeakey.key(F.rng(start, start + (1 << 16) - 1))
    c = subprocess.Popen(["curl", "-fsS", "--retry", "5", "-r", f"{start}-{start + csz - 1}", F.IPSW], stdout=subprocess.PIPE)
    a = subprocess.Popen(["/usr/bin/aea", "decrypt", "-key-value", "base64:" + base64.b64encode(k).decode()], stdin=c.stdout, stdout=subprocess.PIPE)
    c.stdout.close()
    return a.stdout, lambda: (a.wait(), c.wait()) != (0, 0)

def room(d): return shutil.disk_usage(d).free

def fetch(d, lean=False):
    import fetch as F, aeakey
    d.mkdir(parents=True, exist_ok=True); z = None
    for name, (member, digest) in TRUST.items():
        if not (d / name).exists():
            z = z or F.directory(); data = F.member(z[member], d / "part")
            if hashlib.sha256(data).hexdigest() != digest: stop(f"{member}: no es lo que esperaba")
            (d / name).write_bytes(data)
    for name, (member, size, digest) in IMAGES.items():
        out, ok = d / name, d / (name + ".ok")
        if out.exists() and ok.exists() and ok.read_text().strip() == digest: say(f"{name}: ya está"); continue
        if lean and name == "system.img": say("system.img: no se guarda (poco lugar); se copia de Apple directo al disco al armarlo"); continue
        z = z or F.directory(); m, csz, off = z[member]; assert m == 0, "stored, not compressed"
        h = F.rng(off, off + 29); start = off + 30 + u16(h, 26) + u16(h, 28)
        if sys.platform == "darwin" and room(d) < csz + size + (2 << 30) and not (d / (name + ".aea")).exists():
            # Not room for both the encrypted and the decrypted image: decrypt while downloading, without resuming.
            say(f"Descargando y descifrando {name} ({csz / 1e9:.1f} GB) de los servidores de Apple (poco lugar: si se corta, empieza de nuevo)...")
            for attempt in range(3):
                stream, failed = decrypting(member)
                with open(out, "wb") as o: shutil.copyfileobj(stream, o, 16 * MiB)
                if not failed() and out.stat().st_size == size: break
                out.unlink(missing_ok=True); say("  se cortó; empiezo de nuevo..."); time.sleep(30)
            else: stop(f"no se pudo descargar {name}. Revisá la conexión a internet y volvé a correr el mismo comando.")
        elif sys.platform == "darwin":
            enc = d / (name + ".aea")
            say(f"Descargando {member} ({csz / 1e9:.1f} GB) de los servidores de Apple...")
            download(F.IPSW, start, csz, enc)
            with open(enc, "rb") as f: k = aeakey.key(f.read(1 << 16))
            say(f"Descifrando {name} (unos minutos)...")
            with open(enc, "rb") as i, open(out, "wb") as o:      # Apple's own tool, part of macOS
                r = subprocess.run(["/usr/bin/aea", "decrypt", "-key-value", "base64:" + base64.b64encode(k).decode()], stdin=i, stdout=o)
            if r.returncode: out.unlink(); stop(f"aea no pudo descifrar {name} (código {r.returncode}). Volvé a correr el comando.")
        else:                                                      # Linux: stream and decrypt (needs python3-cryptography, liblzfse1)
            subprocess.run([sys.executable, HERE / "system.py", member, out], check=True)
        say(f"Comprobando {name}...")
        if out.stat().st_size != size or sha256(out) != digest:
            out.unlink(); stop(f"{name} no salió bien. Volvé a correr el comando.")
        ok.write_text(digest + "\n")
        if sys.platform == "darwin" and (d / (name + ".aea")).exists(): enc.unlink()

# --- the parts of the image made in Python ---------------------------------------------------------------------------
def guid(s): return uuid.UUID(s).bytes_le

def gpt(f, n, parts):
    """A protective MBR and both GPT copies on a disk of n sectors; parts: (type, first, last, name)."""
    ent = b"".join((guid(t) + uuid.uuid4().bytes_le + struct.pack("<QQQ", a, b, 0) + name.encode("utf-16le").ljust(72, b"\0")).ljust(128, b"\0") for t, a, b, name in parts).ljust(128 * 128, b"\0")
    disk = uuid.uuid4().bytes_le
    def hdr(me, other, tab):
        h = b"EFI PART" + struct.pack("<IIIIQQQQ", 0x10000, 92, 0, 0, me, other, 34, n - 34) + disk + struct.pack("<QIII", tab, 128, 128, zlib.crc32(ent))
        return (h[:16] + struct.pack("<I", zlib.crc32(h)) + h[20:]).ljust(512, b"\0")
    mbr = bytearray(512); struct.pack_into("<BBBBBBBBII", mbr, 446, 0, 0, 2, 0, 0xEE, 255, 255, 255, 1, min(n - 1, 0xFFFFFFFF)); mbr[510:] = b"\x55\xaa"
    f.seek(0); f.write(bytes(mbr) + hdr(1, n - 1, 2) + ent + bytes(2048 * 512 - 34 * 512))
    f.seek((n - 33) * 512); f.write(ent + hdr(n - 1, 1, n - 33))

def layout(size):
    """Where the three containers go on a disk of size bytes: [(type, first sector, last sector, name, template)]."""
    n = size // 512; end = n - TAIL // 512; out = []
    for t, name, blocks, blob in reversed(TEMPLATES):
        first = (end - blocks * 8) // 2048 * 2048; out.insert(0, (t, first, first + blocks * 8 - 1, name, blob)); end = first
    if end - 2048 < (20 << 30) // 512: stop("el pendrive es muy chico: hacen falta al menos 32 GB")     # macOS takes 17 GB
    return [(APFS_TYPE, 2048, end - 1, "Macintosh HD", None)] + out

def create(img, size, system):
    """The image before macOS touches it: the partition table, Apple's System container, the two small containers.
    system: Apple's System image, a file or (with little room) a stream straight from Apple; its SHA-256 is checked here."""
    member, s, digest = IMAGES["system.img"]; parts = layout(size); h = hashlib.sha256()
    if s > (parts[0][2] - parts[0][1] + 1) * 512: stop("el pendrive es muy chico")
    with open(img, "wb") as f:
        # Macintosh HD starts as big as Apple's container and the space after it is left free: "diskutil apfs
        # resizeContainer ... 0" grows a container only into free space that follows its partition, never inside it.
        first = parts[0][1]; table = [(parts[0][0], first, first + (s + MiB - 1) // MiB * (MiB // 512) - 1, parts[0][3])] + [p[:4] for p in parts[1:]]
        f.truncate(size); gpt(f, size // 512, table)
        f.seek(parts[0][1] * 512); done = 0
        with (open(system, "rb") if isinstance(system, (str, Path)) else system) as i:
            for b in iter(lambda: i.read(16 * MiB), b""):       # every block, zeros too: the image is sparse, the stick is not blank
                f.write(b); h.update(b); done += len(b)
                if done // (2 << 30) != (done - len(b)) // (2 << 30): say(f"  {done >> 30} de {s >> 30} GB")
        if done != s or h.hexdigest() != digest: stop("el sistema de Apple no llegó bien (se cortó la descarga o el archivo está dañado). Volvé a correr el comando.")
        for t, a, b, name, blob in parts[1:]:
            f.seek(a * 512); f.write(bytes(32 * MiB)); raw = zlib.decompress(base64.b64decode(blob))
            for p in range(0, len(raw), 4 + B): f.seek(a * 512 + u32(raw, p) * B); f.write(raw[p + 4:p + 4 + B])
    return parts

def partitions(img):
    """(first byte, size) of each GPT partition of img."""
    with open(img, "rb") as f:
        f.seek(512); h = f.read(92); assert h[:8] == b"EFI PART", "not a GPT disk"; at, n, sz = struct.unpack_from("<QII", h, 72)
        f.seek(at * 512); t = f.read(n * sz)
    return [(u64(e, 32) * 512, (u64(e, 40) - u64(e, 32) + 1) * 512) for e in (t[i:i + sz] for i in range(0, len(t), sz)) if e[:16] != bytes(16)]

class Container:
    """An unmounted APFS container in a file: its newest checkpoint and the volume superblocks it names."""
    def __init__(self, f, base):
        self.f, self.base = f, base; b0 = self.blk(0); assert b0[32:36] == b"NXSB" and u32(b0, 36) == B, "no APFS container here"
        d, n = u64(b0, 112), u32(b0, 104); self.desc = (d, n); self.data = (u64(b0, 120), u32(b0, 108))
        self.xid, self.sbn, self.sb = max((u64(b, 16), d + i, b) for i in range(n) if (b := self.blk(d + i))[32:36] == b"NXSB" and b[:8] == fletcher(b))
        assert not u32(b0, 104) >> 31 and not u32(b0, 108) >> 31, "checkpoint areas that are not contiguous"
    def blk(self, n): self.f.seek(self.base + n * B); return bytearray(self.f.read(B))
    def put(self, n, b): b[:8] = fletcher(b); self.f.seek(self.base + n * B); self.f.write(b)
    def volumes(self):
        """{slot: block of the volume superblock}, from the container's object map (a single leaf, as Apple leaves it)."""
        om = self.blk(u64(self.blk(u64(self.sb, 160)), 48)); assert u16(om, 32) & 7 == 7, "object map with more than one level"
        to, tl = struct.unpack_from("<HH", om, 40); where = {}
        for i in range(u32(om, 36)):
            k, v = struct.unpack_from("<HH", om, 56 + to + 4 * i); oid, xid = struct.unpack_from("<QQ", om, 56 + to + tl + k)
            if xid <= self.xid and xid >= where.get(oid, (0, 0))[0]: where[oid] = (xid, u64(om, B - 40 - v + 8))
        return {i: where[u64(self.sb, 184 + 8 * i)][1] for i in range(100) if u64(self.sb, 184 + 8 * i)}
    def spaceman(self):
        d, n = self.data; oid = u64(self.sb, 152)
        return max((u64(b, 16), d + i, b) for i in range(n) if (b := self.blk(d + i)) and u32(b, 24) & 0xFFFF == 5 and u64(b, 8) == oid)[1:]

def fletcher(b):
    a = c = 0; m = 0xFFFFFFFF
    for w in struct.unpack_from("<1022I", b, 8): a = (a + w) % m; c = (c + a) % m
    lo = m - (a + c) % m; return struct.pack("<II", lo, m - (a + lo) % m)

def group(c):
    """System (slot 0) and Data (slot 1) become one volume group, named by Data's UUID, as tools/apfsvol.py group:0,1 did on
    the QEMU disk. diskutil only makes groups with a System volume that is in one already."""
    vols = c.volumes(); at = [vols[0], vols[1]]; vs = [c.blk(n) for n in at]
    if [u16(v, 964) for v in vs] != [1, 64]: stop("los volúmenes no son System y Data")
    for n, v in zip(at, vs):
        v[0x3F0:0x400] = vs[1][240:256]; struct.pack_into("<Q", v, 40, u64(v, 40) | 0x10); c.put(n, v)     # APFS_FEATURE_VOLGRP_SYSTEM_INO_SPACE

def settle(c):
    """The blocks that APFS may read without having written them, which settle_all turns from holes of the sparse image into
    real zeros: the checkpoint areas, read whole when the disk is mounted, and the space manager's chunk tables and bitmaps,
    which have no checksum. Elsewhere APFS reads only blocks it wrote, so the stick writer can skip what was never written."""
    keep = set(range(c.desc[0], c.desc[0] + c.desc[1])) | set(range(c.data[0], c.data[0] + c.data[1]))
    smn, sm = c.spaceman(); cib, cab, off = u32(sm, 64), u32(sm, 68), u32(sm, 80)
    keep |= set(range(u64(sm, 176), u64(sm, 176) + u64(sm, 152))) | set(range(u64(sm, 168), u64(sm, 168) + u32(sm, 164)))
    tables = [u64(sm, off + 8 * i) for i in range(cab or cib)]
    if cab:                                                       # address blocks, each naming chunk-info blocks
        cabs = tables; tables = []
        for a in cabs: t = c.blk(a); keep.add(a); tables += [u64(t, 40 + 8 * i) for i in range(u32(t, 36))]
    for a in tables:
        t = c.blk(a); keep.add(a); keep |= {u64(t, 40 + 32 * i + 24) for i in range(u32(t, 36))} - {0}
    return keep

def settle_all(c):
    for n in sorted(settle(c)): b = c.blk(n); c.f.seek(c.base + n * B); c.f.write(b)

def system_uuid(img):
    with open(img, "rb") as f:
        c = Container(f, partitions(img)[0][0]); v = c.blk(c.volumes()[0])
        return str(uuid.UUID(bytes=bytes(v[240:256]))).upper()

def check(img):
    """The volumes, roles and group the boot needs, read back from the finished image."""
    want = {0: ("Macintosh HD", 1), 1: ("Data", 64), 2: ("Preboot", 16)}
    with open(img, "rb") as f:
        c = Container(f, partitions(img)[0][0]); vols = c.volumes(); vs = {i: c.blk(n) for i, n in vols.items()}
        got = {i: (bytes(v[704:960]).split(b"\0")[0].decode(), u16(v, 964)) for i, v in vs.items()}
        if any(got.get(i) != w for i, w in want.items()): stop(f"los volúmenes no quedaron bien: {got}")
        if not vs[0][0x3F0:0x400] == vs[1][0x3F0:0x400] == vs[1][240:256]: stop("System y Data no quedaron en un grupo")
        say(f"  contenedor de {u64(c.sb, 40) * B / 1e9:.0f} GB: " + ", ".join(f"{n} ({r:#x})" for n, r in got.values()))

# --- the Mac's part ------------------------------------------------------------------------------------------------
def run(*cmd, ok=(0,)):
    say("  $ " + " ".join(map(str, cmd)))
    r = subprocess.run(list(map(str, cmd)), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode not in ok: stop(f"falló {cmd[0]} ({r.returncode}):", r.stdout.strip()[-3000:])
    return r.stdout

def plist(*cmd): return plistlib.loads(subprocess.run(list(map(str, cmd)), check=True, stdout=subprocess.PIPE).stdout)
CONTAINER_HINT = "EF57347C-0000-11AA-AA11-00306543ECAC"            # the container disks macOS makes for APFS partitions

def attach(path, *opts):
    """Attach a raw image; returns its own disk (not the container disks macOS adds for APFS) and every entity."""
    ents = plist("hdiutil", "attach", "-plist", "-nobrowse", "-imagekey", "diskimage-class=CRawDiskImage", *opts, path)["system-entities"]
    whole = [e["dev-entry"] for e in ents if re.fullmatch(r"/dev/disk\d+", e["dev-entry"]) and e.get("content-hint") != CONTAINER_HINT]
    if len(whole) != 1: stop(f"hdiutil attach {path}: {ents}")
    return whole[0], ents

def detach(dev):
    if subprocess.run(["hdiutil", "detach", dev], stdout=subprocess.DEVNULL).returncode: run("hdiutil", "detach", "-force", dev, ok=(0, 1))

def container(store):
    for c in plist("diskutil", "apfs", "list", "-plist")["Containers"]:
        if any(s["DeviceIdentifier"] == store for s in c["PhysicalStores"]): return c
    stop(f"no encuentro el contenedor APFS de {store}")

def mount(dev, where, rw=False):
    """Mount dev at our own folder (never /Volumes/Macintosh HD, which can be this Mac's own disk), with owners."""
    where.mkdir(); run("diskutil", "mount", "-mountOptions", "nobrowse", "-mountPoint", where, dev); run("diskutil", "enableOwnership", dev)
    if os.path.realpath(plist("diskutil", "info", "-plist", dev).get("MountPoint", "")) != os.path.realpath(where): stop(f"{dev} no quedó montado en {where}")
    if rw: run("mount", "-uw", where)
    return where

def rm(*paths):
    paths = [p for p in paths if os.path.lexists(p)]
    if not paths: return
    say(f"  $ rm -rf {paths[0]}" + (f" (y {len(paths) - 1} más)" if len(paths) > 1 else ""))
    r = subprocess.run(["rm", "-rf", "--", *map(str, paths)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode: stop("falló rm:", r.stdout.strip()[-3000:])

def build(d, img, size, boot_uuid=SYSTEM_UUID):
    if sys.platform != "darwin" or os.geteuid(): stop("esto corre en un Mac, con sudo")
    if not (d / "cryptex.img.ok").exists(): stop(f"falta {d / 'cryptex.img'}: primero disk.py fetch")
    os.umask(0o022); img = Path(img); img.unlink(missing_ok=True)
    if (d / "system.img.ok").exists():
        say(f"Armando el disco ({size / 1e9:.0f} GB, la mayor parte vacía): copiando el sistema de Apple...")
        create(img, size, d / "system.img")
    else:                                                         # fetch-lean: from Apple straight into the image
        say(f"Armando el disco ({size / 1e9:.0f} GB, la mayor parte vacía): descargando el sistema de Apple directo al disco (11,7 GB)...")
        stream, failed = decrypting(IMAGES["system.img"][0])
        try: create(img, size, stream)
        finally:
            if failed(): stop("la descarga del sistema se cortó. Volvé a correr el mismo comando.")
    if system_uuid(img) != boot_uuid: stop("el sistema de Apple no es el esperado")
    root = Path(tempfile.mkdtemp(prefix="malum-pi4-")); disk = cx = None
    try:
        disk, _ = attach(img, "-nomount")
        parts = sorted(("/dev/" + p["DeviceIdentifier"] for p in plist("diskutil", "list", "-plist", disk)["AllDisksAndPartitions"][0]["Partitions"]), key=lambda s: int(s.rsplit("s", 1)[1]))
        store = parts[0][5:]; c = container(store); ref = c["ContainerReference"]
        sysvol = [v for v in c["Volumes"] if v.get("APFSVolumeUUID", "").upper() == boot_uuid and "System" in v.get("Roles", [])]
        if len(c["Volumes"]) != 1 or len(sysvol) != 1: stop(f"{store} no tiene sólo el volumen System esperado")
        say("Agrandando el contenedor y agregando los volúmenes Data y Preboot...")
        run("diskutil", "apfs", "resizeContainer", store, "0")
        run("diskutil", "apfs", "addVolume", ref, "APFS", "Data", "-role", "D", "-nomount")
        run("diskutil", "apfs", "addVolume", ref, "APFS", "Preboot", "-role", "B", "-nomount")
        vols = {r: v["DeviceIdentifier"] for v in container(store)["Volumes"] for r in v.get("Roles", [])}
        if not {"System", "Data", "Preboot"} <= set(vols): stop(f"faltan volúmenes: {vols}")
        S = mount("/dev/" + vols["System"], root / "System", rw=True); D = mount("/dev/" + vols["Data"], root / "Data"); P = mount("/dev/" + vols["Preboot"], root / "Preboot")
        version = plistlib.loads((S / "System/Library/CoreServices/SystemVersion.plist").read_bytes())
        if version.get("ProductBuildVersion") != BUILD or os.path.realpath(S) == "/": stop("el volumen montado no es el de la imagen")

        say("Sacando lo que la Pi no usa...")
        for t in TRIM: rm(*sorted((S / t).iterdir()) if (S / t).is_dir() else ())
        apps = S / "System/Applications"
        if not (apps / "System Settings.app").is_dir() or not (apps / "Utilities/Terminal.app").is_dir(): stop("no encuentro Ajustes o Terminal en el sistema")
        rm(*sorted(p for p in apps.iterdir() if p.name not in APPS_KEEP), *sorted(p for p in (apps / "Utilities").iterdir() if p.name not in UTILITIES_KEEP))
        say("Copiando la plantilla de Data, y la cuenta pi...")
        run("ditto", "--nopreserveHFSCompression", S / "System/Library/Templates/Data", D)
        import macos_account
        with tempfile.TemporaryDirectory() as t:
            rec, kc = Path(t, "rec.plist"), Path(t, "kc")
            macos_account.write_private(rec, plistlib.dumps(macos_account.record(*ACCOUNT), fmt=plistlib.FMT_BINARY))
            macos_account.write_private(kc, macos_account.kcpassword(ACCOUNT[1]))
            macos_account.install(D, S, rec, kc)
        run(sys.executable, HERE / "light.py", D)
        metal = d / "metal/MalumV3DMetal.bundle"                 # gpu/: Metal on the Pi's GPU (build.sh unpacks it; its hashes are trusted)
        if metal.is_dir():
            say("Instalando el plug-in de Metal para la GPU de la Pi...")
            run("ditto", metal, S / "System/Library/Extensions/MalumV3DMetal.bundle")
            run("chown", "-R", "0:0", S / "System/Library/Extensions/MalumV3DMetal.bundle")
        # Tests of the GPU's drawing: MALUM_OFF="wsair" (words of the plug-in's switch file /private/tmp/malum_off, read every
        # half second by WindowServer) is written there at every boot. "wsair": Core Animation's own shaders are not compiled for
        # the GPU, only the plug-in's hand-written paths draw.
        off = os.environ.get("MALUM_OFF", "")
        if off:
            if not all(c.isalnum() or c == " " for c in off): stop("MALUM_OFF: solo letras, números y espacios")
            job = {"Label": "local.darwin-bcm2711.malum-off", "RunAtLoad": True,
                   "ProgramArguments": ["/bin/sh", "-c", f"echo {off} > /private/tmp/malum_off"]}
            p = D / "Library/LaunchDaemons/local.darwin-bcm2711.malum-off.plist"
            p.parent.mkdir(parents=True, exist_ok=True); p.write_bytes(plistlib.dumps(job)); p.chmod(0o644); os.chown(p, 0, 0)
            say(f"Prueba de GPU: {off}")

        say("Copiando el cryptex del sistema (librerías y caché dyld; unos minutos)...")
        cx, ents = attach(d / "cryptex.img", "-readonly", "-mountroot", root)
        src = Path(next(e["mount-point"] for e in ents if "mount-point" in e))
        os_dir = S / "System/Cryptexes/OS"
        if not os_dir.is_symlink(): stop("System/Cryptexes/OS no es el link de Apple")
        os_dir.unlink(); os_dir.mkdir(0o755)
        run("ditto", "--nopreserveHFSCompression", src, os_dir)
        rm(*[Path(t, n) for t, ds, fs in os.walk(os_dir) for n in ds + fs if any(fnmatch.fnmatch(n, p) for p in CRYPTEX_SKIP)], *(os_dir / p for p in CRYPTEX_SKIP_DIRS))
        detach(cx); cx = None
        for link, target in LINKS.items():
            if os.path.lexists(S / link): stop(f"{link} ya existe")
            os.symlink(target, S / link)
        fips = S / "usr/libexec/cc_fips_test"; os.rename(fips, str(fips) + ".orig"); os.symlink("../bin/true", fips)
        (P / "Cryptexes").mkdir(0o755); os.symlink("/System/Cryptexes/OS", P / "Cryptexes/OS")
        if not (S / "System/Library/dyld/dyld_shared_cache_arm64e").is_file(): stop("falta la caché dyld")
        run("sync")
    finally:
        for dev in (cx, disk):
            if dev: detach(dev)
        for p in [*root.iterdir(), root]:                       # empty mount points only: never delete into a mounted volume
            try: os.rmdir(p)
            except OSError: say(f"  quedó {p}")
    finish(img)
    if os.environ.get("SUDO_UID"): os.chown(img, int(os.environ["SUDO_UID"]), int(os.environ["SUDO_GID"]))

def finish(img):
    """The steps after macOS: the volume group and the settled holes, then a check."""
    say("Uniendo System y Data en un grupo de volúmenes...")
    with open(img, "r+b") as f:
        for i, (at, n) in enumerate(partitions(img)):
            c = Container(f, at)
            if i == 0: group(c)
            settle_all(c)
    check(img)

def main():
    a = sys.argv[1:]
    if a[:1] == ["fetch"] and len(a) == 2: fetch(Path(a[1]))
    elif a[:1] == ["fetch-lean"] and len(a) == 2: fetch(Path(a[1]), lean=True)
    elif a[:1] == ["image"] and len(a) == 4:
        try: build(Path(a[1]), a[2], int(a[3]) // MiB * MiB)
        except BaseException: Path(a[2]).unlink(missing_ok=True); raise      # a half-made disk only takes up room
    elif a == ["uuid"]: print(SYSTEM_UUID)
    elif a[:1] == ["uuid"] and len(a) == 2: print(system_uuid(a[1]))
    else: sys.exit(__doc__)

if __name__ == "__main__": main()
