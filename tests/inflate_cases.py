import os, random, struct, sys, zlib
random.seed(4); w = sys.stdout.buffer
def put(d, lv, st):
    c = zlib.compressobj(lv, zlib.DEFLATED, -15, 9, st); z = c.compress(d) + c.flush(); w.write(struct.pack("<II", len(d), len(z)) + z + d)
for d in (b"", b"a", bytes(100000), os.urandom(70000), bytes(range(256)) * 300):
    for lv in (0, 1, 6, 9):
        for st in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_HUFFMAN_ONLY, zlib.Z_FIXED, zlib.Z_RLE): put(d, lv, st)
for f in sys.argv[1:]:
    d = open(f, "rb").read()
    for _ in range(60): o = random.randrange(max(1, len(d) - (1 << 18))); put(d[o:o + (1 << 18)], 9, 0)
