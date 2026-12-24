#!/usr/bin/env python3
"""Grow an unmounted APFS container in place: apfsgrow.py FILE [OFFSET]. A chunk is 128 MB; one index block holds 126
(16.9 GB), the size it grows to. The pool of blocks for the space bitmaps moves to a bigger place, as Apple's driver demands."""
import struct, sys
B, PER = 4096, 32768
def fletcher(b):
    a = c = 0; m = 0xffffffff
    for w in struct.unpack_from("<1022I", b, 8): a = (a + w) % m; c = (c + a) % m
    lo = m - (a + c) % m; return struct.pack("<II", lo, m - (a + lo) % m)
f = open(sys.argv[1], "r+b"); BASE = int(sys.argv[2]) if len(sys.argv) > 2 else 0
def blk(n): f.seek(BASE + n * B); return bytearray(f.read(B))
def raw(n, b): f.seek(BASE + n * B); f.write(b)
def check(b, n): assert bytes(b[:8]) == fletcher(b), f"block {n} is damaged"; return b
def put(n, b): b[:8] = fletcher(b); f.seek(BASE + n * B); f.write(b)
u32 = lambda b, o: struct.unpack_from("<I", b, o)[0]
u64 = lambda b, o: struct.unpack_from("<Q", b, o)[0]
b0 = check(blk(0), 0); assert b0[32:36] == b"NXSB" and u32(b0, 36) == B
base, n = u64(b0, 112), u32(b0, 104)
sbs = [(u64(b, 16), base + i, b) for i in range(n) if (b := blk(base + i))[32:36] == b"NXSB"]; xid, sbn, sb = max(sbs); check(sb, sbn)
data, dn, oid = u64(sb, 120), u32(sb, 108), u64(sb, 152)
xs, smn, sm = max((u64(b, 16), data + i, b) for i in range(dn) if (b := blk(data + i)) and u32(b, 24) & 0xffff == 5 and u64(b, 8) == oid); check(sm, smn); assert xs == xid
blocks, chunks, cibs, cabs, free = *struct.unpack_from("<QQII", sm, 48), u64(sm, 72); assert u64(sb, 40) == blocks and cibs == 1 and cabs == 0
want = u32(sm, 40)
cibn = u64(sm, u32(sm, 80)); cib = check(blk(cibn), cibn); assert u32(cib, 36) == chunks
o = 40 + 32 * (chunks - 1); x, addr, count, fr, bm = struct.unpack_from("<QQIIQ", cib, o); add = PER - count
if add:
    struct.pack_into("<II", cib, o + 16, PER, fr + add)
    if bm:
        m = blk(bm)
        for i in range(count, PER): m[i // 8] &= ~(1 << i % 8)
        raw(bm, m)
for i in range(chunks, want): struct.pack_into("<QQIIQ", cib, 40 + 32 * i, 0, i * PER, PER, PER, 0)
struct.pack_into("<I", cib, 36, want); new = want * PER; free += new - blocks
struct.pack_into("<QQ", sm, 48, new, want)
# The pool: 3 blocks for each chunk and index block, in one piece.
old_n, old_ip, ipn = u64(sm, 152), u64(sm, 176), 3 * (want + 1)
if old_n != ipn:
    assert u32(sm, 160) == 1 and old_n < ipn
    def clear(a, n, used):                                    # mark blocks a..a+n in the chunks' bitmaps
        global free
        for i in range(a, a + n):
            e = 40 + 32 * (i // PER); m = maps[i // PER]; j = i % PER; assert (m[j // 8] >> j % 8 & 1) != used
            m[j // 8] ^= 1 << j % 8; d = -1 if used else 1; struct.pack_into("<I", cib, e + 20, u32(cib, e + 20) + d); free += d
    maps = {i: blk(u64(cib, 40 + 32 * i + 24)) for i in range(want) if u64(cib, 40 + 32 * i + 24)}
    for c, m in sorted(maps.items(), reverse=True):
        bits = "".join(format(x, "08b")[::-1] for x in m); at = bits.find("0" * ipn)
        if at >= 0: ip = c * PER + at; break
    else: raise SystemExit("no room for the pool")
    clear(ip, ipn, 1); clear(old_ip, old_n, 0); move = ip - old_ip
    for i in range(old_n): raw(ip + i, blk(old_ip + i))
    for i in range(want):
        e = 40 + 32 * i + 24
        if u64(cib, e): struct.pack_into("<Q", cib, e, u64(cib, e) + move); raw(u64(cib, e), maps[i])
    cibn += move; struct.pack_into("<Q", sm, u32(sm, 80), cibn); struct.pack_into("<Q", cib, 8, cibn); struct.pack_into("<Q", sm, 176, ip); struct.pack_into("<Q", sm, 152, ipn)
    if u64(sm, 208):                                          # its queue of blocks to be freed names them by address
        qn, q = next((data + i, b) for i in range(dn) if (b := blk(data + i)) and u64(b, 8) == u64(sm, 208) and u64(b, 16) == xid)
        assert u32(q, 32) == 7 and u32(q, 24) & 0xffff == 2; to, tl = struct.unpack_from("<HH", q, 40)
        for i in range(u32(q, 36)): k = 56 + to + tl + struct.unpack_from("<H", q, 56 + to + 4 * i)[0] + 8; struct.pack_into("<Q", q, k, u64(q, k) + move)
        put(qn, q)
struct.pack_into("<Q", sm, 72, free); put(cibn, cib); put(smn, sm)
for n, b in ((sbn, sb), (0, b0)): struct.pack_into("<Q", b, 40, new); struct.pack_into("<I", b, 180, min(100, -(-new * B // (512 << 20)))); put(n, b)
if not BASE: f.truncate(new * B)
print(f"{blocks} -> {new} blocks, {free * B / 1e9:.2f} GB free")
