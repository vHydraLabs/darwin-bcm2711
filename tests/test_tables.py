"""The translator must leave constant tables inside __TEXT_EXEC alone: test_tables.py RAW TRANSLATED"""
import hashlib, sys
B = 0xFFFFFE0007004000; a, b = (open(p, "rb").read() for p in sys.argv[1:3])
K256 = bytes.fromhex("982f8a42"); bad = 0; n = 0; i = a.find(K256)
while i >= 0:
    n += 1
    if a[i:i + 256] != b[i:i + 256]: bad += 1; print("K256 changed at", hex(B + i))
    i = a.find(K256, i + 4)
print(n, "SHA-256 tables,", bad, "changed"); sys.exit(bad != 0)
