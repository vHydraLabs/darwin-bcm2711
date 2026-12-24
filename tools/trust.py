#!/usr/bin/env python3
"""Merge Apple's trust caches into one (version 2, sorted): trust.py OUT IN... XNU ignores the third and later ones."""
import struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from pack import unwrap_im4p
seen, head = {}, None
for p in sys.argv[2:]:
    b = unwrap_im4p(Path(p).read_bytes()); v, n = struct.unpack_from("<I", b)[0], struct.unpack_from("<I", b, 20)[0]; size = {1: 22, 2: 24}[v]; assert len(b) >= 24 + n * size
    head = head or b[4:20]
    # SECURITY: the launch constraint (byte 22) is cleared: it can only be met from a sealed system volume.
    for i in range(n): e = b[24 + i * size:][:22]; seen.setdefault(e[:20], e + b"\0\0")
Path(sys.argv[1]).write_bytes(struct.pack("<I", 2) + head + struct.pack("<I", len(seen)) + b"".join(seen[k] for k in sorted(seen))); print(len(seen), "programs")
