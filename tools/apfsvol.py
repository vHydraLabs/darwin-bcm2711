#!/usr/bin/env python3
"""Add empty volumes to an unmounted APFS container: apfsvol.py FILE OFFSET EMPTY NAME=ROLE...
EMPTY is a container made by mkapfs (linux-apfs/apfsprogs); its empty volume is copied in, block by block.
N:ROLE instead of NAME=ROLE only sets the role of the volume in slot N, and group:0,1 makes System (slot 0) and Data (slot 1) one volume group."""
import struct, sys, uuid
B, PER = 4096, 32768
def fletcher(b):
    a = c = 0; m = 0xffffffff
    for w in struct.unpack_from("<1022I", b, 8): a = (a + w) % m; c = (c + a) % m
    lo = m - (a + c) % m; return struct.pack("<II", lo, m - (a + lo) % m)
u16 = lambda b, o: struct.unpack_from("<H", b, o)[0]
u32 = lambda b, o: struct.unpack_from("<I", b, o)[0]
u64 = lambda b, o: struct.unpack_from("<Q", b, o)[0]
def s64(b, o, v): struct.pack_into("<Q", b, o, v)
class Container:
    def __init__(self, path, base=0, mode="rb"):
        self.f, self.base = open(path, mode), base; b0 = self.blk(0); assert b0[32:36] == b"NXSB" and b0[:8] == fletcher(b0)
        d, n = u64(b0, 112), u32(b0, 104); self.xid, self.sbn, self.sb = max((u64(b, 16), d + i, b) for i in range(n) if (b := self.blk(d + i))[32:36] == b"NXSB" and b[:8] == fletcher(b))
        self.leaf = u64(self.blk(u64(self.sb, 160)), 48)
    def blk(self, n): self.f.seek(self.base + n * B); return bytearray(self.f.read(B))
    def put(self, n, b, sum=1):
        if sum: b[:8] = fletcher(b)
        self.f.seek(self.base + n * B); self.f.write(b)
def omap(n):                                                  # leaf of an object map: oid, offset of its value
    assert u16(n, 32) & 7 == 7, "object map with more than one level"; to, tl = struct.unpack_from("<HH", n, 40)
    for i in range(u32(n, 36)): k, v = struct.unpack_from("<HH", n, 56 + to + 4 * i); yield u64(n, 56 + to + tl + k), B - 40 - v
def main():
    c, e = Container(sys.argv[1], int(sys.argv[2]), "r+b"), Container(sys.argv[3]); sb = c.sb
    data, dn = u64(sb, 120), u32(sb, 108)
    smn, sm = next((data + i, b) for i in range(dn) if u32(b := c.blk(data + i), 24) & 0xffff == 5 and u64(b, 16) == c.xid)
    assert u32(sm, 64) == 1 and u32(sm, 68) == 0; cibn = u64(sm, u32(sm, 80)); cib = c.blk(cibn)
    maps = [(i, u64(cib, 40 + 32 * i + 24)) for i in range(u32(cib, 36))]; ci, mapn = next((i, m) for i, m in maps if m and u32(cib, 40 + 32 * i + 20) >= 64); bits = c.blk(mapn)
    def alloc():
        j = next(j for j in range(B) if bits[j] != 255); k = next(k for k in range(8) if not bits[j] >> k & 1); bits[j] |= 1 << k
        struct.pack_into("<I", cib, 40 + 32 * ci + 20, u32(cib, 40 + 32 * ci + 20) - 1); s64(sm, 72, u64(sm, 72) - 1); return ci * PER + j * 8 + k
    src = e.blk(u64(e.blk(e.leaf), next(omap(e.blk(e.leaf)))[1] + 8)); tree = c.blk(c.leaf)
    for spec in sys.argv[4:]:
        if spec.startswith("group:"):
            slots = [int(x) for x in spec[6:].split(",")]; where = {k: u64(tree, o + 8) for k, o in omap(tree)}; at = [where[u64(sb, 184 + 8 * n)] for n in slots]; vs = [c.blk(n) for n in at]
            assert [u16(v, 964) for v in vs] == [1, 64], "slots must be System, then Data"
            for n, v in zip(at, vs): v[0x3f0:0x400] = vs[1][240:256]; s64(v, 40, u64(v, 40) | 0x10); c.put(n, v)
            continue
        if ":" in spec:
            n, role = spec.split(":"); at = next(u64(tree, o + 8) for (k, o) in omap(tree) if k == u64(sb, 184 + 8 * int(n))); v = c.blk(at); struct.pack_into("<H", v, 964, int(role, 0)); c.put(at, v); continue
        name, role = spec.split("="); v = bytearray(src); assert v[32:36] == b"APSB"
        slot = next(i for i in range(100) if not u64(sb, 184 + 8 * i)); assert slot < u32(sb, 180), "the container is too small for one more volume"
        oid = u64(sb, 88); s64(sb, 88, oid + 1); s64(sb, 184 + 8 * slot, oid)
        def copy(n, edit=lambda b: None, phys=True):
            b, at = e.blk(n), alloc(); s64(b, 16, c.xid); edit(b)
            if phys: s64(b, 8, at)
            c.put(at, b); return at
        def fix(b):
            for _, o in omap(b): s64(b, o + 8, copy(u64(b, o + 8), phys=False))
        s64(v, 128, copy(u64(src, 128), lambda b: s64(b, 48, copy(u64(b, 48), fix)))); s64(v, 144, copy(u64(src, 144))); s64(v, 152, copy(u64(src, 152)))
        s64(v, 8, oid); s64(v, 16, c.xid); struct.pack_into("<I", v, 36, slot); v[240:256] = uuid.uuid4().bytes; v[704:960] = name.encode().ljust(256, b"\0"); struct.pack_into("<H", v, 964, int(role, 0)); at = alloc(); c.put(at, v)
        n = u32(tree, 36); to, tl = struct.unpack_from("<HH", tree, 40); fo, fl = struct.unpack_from("<HH", tree, 44); assert 4 * n + 4 <= tl and fl >= 32
        vo = B - 40 - (56 + to + tl + fo + fl) + 16; ko = 56 + to + tl + fo; struct.pack_into("<QQ", tree, ko, oid, c.xid); struct.pack_into("<IIQ", tree, B - 40 - vo, 0, B, at)
        struct.pack_into("<HH", tree, 56 + to + 4 * n, fo, vo); struct.pack_into("<HH", tree, 44, fo + 16, fl - 32); struct.pack_into("<I", tree, 36, n + 1); s64(tree, B - 16, u64(tree, B - 16) + 1)
        print(name, role, "slot", slot, "uuid", str(uuid.UUID(bytes=bytes(v[240:256]))).upper())
    c.put(mapn, bits, 0); c.put(cibn, cib); c.put(smn, sm); c.put(c.leaf, tree); c.put(c.sbn, sb); b0 = c.blk(0); b0[88:96] = sb[88:96]; b0[184:984] = sb[184:984]; c.put(0, b0)
if __name__ == "__main__": main()
