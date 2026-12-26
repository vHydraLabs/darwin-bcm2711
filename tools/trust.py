#!/usr/bin/env python3
"""Merge Apple's trust caches into one (version 2, sorted): trust.py OUT IN... XNU ignores the third and later ones.

IN may also be a program of our own (arm64 Mach-O with an ad-hoc signature, see user/, or a universal one such as
prebuilt/metal.tar.xz's plug-in): its hashes are added."""
import hashlib, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from pack import unwrap_im4p
seen, head = {}, None
def cdhash(b):
    at = 32
    for _ in range(struct.unpack_from("<I", b, 16)[0]):
        cmd, size, off = struct.unpack_from("<III", b, at); at += size
        if cmd == 0x1d:                                         # LC_CODE_SIGNATURE: a list of blobs; type 0 is the code directory
            for i in range(struct.unpack_from(">I", b, off + 8)[0]):
                kind, o = struct.unpack_from(">II", b, off + 12 + 8 * i)
                if kind == 0: cd = b[off + o:]; assert cd[37] == 2, "SHA-256 only"; return hashlib.sha256(cd[:struct.unpack_from(">I", cd, 4)[0]]).digest()[:20]
    raise SystemExit("not signed")
for p in sys.argv[2:]:
    b = Path(p).read_bytes()
    if b[:4] == b"\xca\xfe\xba\xbe":                             # universal: every slice has a signature of its own
        for i in range(struct.unpack_from(">I", b, 4)[0]):
            off, size = struct.unpack_from(">II", b, 8 + 20 * i + 8); h = cdhash(b[off:off + size]); seen[h] = h + b"\2\0\0\0"; print(p, h.hex())
        continue
    if b[:4] == b"\xcf\xfa\xed\xfe": h = cdhash(b); seen[h] = h + b"\2\0\0\0"; print(p, h.hex()); continue
    b = unwrap_im4p(b); v, n = struct.unpack_from("<I", b)[0], struct.unpack_from("<I", b, 20)[0]; size = {1: 22, 2: 24}[v]; assert len(b) >= 24 + n * size
    head = head or b[4:20]
    # SECURITY: the launch constraint (byte 22) is cleared: it can only be met from a sealed system volume.
    for i in range(n): e = b[24 + i * size:][:22]; seen.setdefault(e[:20], e + b"\0\0")
Path(sys.argv[1]).write_bytes(struct.pack("<I", 2) + head + struct.pack("<I", len(seen)) + b"".join(seen[k] for k in sorted(seen))); print(len(seen), "programs")
