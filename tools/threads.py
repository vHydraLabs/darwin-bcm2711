#!/usr/bin/env python3
"""Show the stacks of blocked kernel threads from a RAM dump: threads.py SYMS QMP_SOCKET|DUMP [filter-regex]"""
import bisect, json, os, re, socket, struct, sys, tempfile
import numpy as np
S = sorted((int(l.split()[0], 16), l.split(None, 2)[-1].strip()) for l in open(sys.argv[1])); A = [s[0] for s in S]
def nm(a):
    i = bisect.bisect_right(A, a) - 1; return f"{S[i][1]}+{a - A[i]:#x}"
src = sys.argv[2]
if os.path.isfile(src): f = src
else:
    f = tempfile.mktemp(dir=os.path.dirname(src)); s = socket.socket(socket.AF_UNIX); s.connect(src); r = s.makefile("rw"); r.readline()
    for c in ({"execute": "qmp_capabilities"}, {"execute": "pmemsave", "arguments": {"val": 0x40000000, "size": 0x40000000, "filename": f}}):
        r.write(json.dumps(c) + "\n"); r.flush()
        while "return" not in (x := json.loads(r.readline())):
            if "error" in x: raise SystemExit(x)
m = np.memmap(f, "<u8", "r"); T0, T1 = 0xFFFFFE0007D7C000, 0xFFFFFE000A3B8000
lr = np.nonzero((m[1:] >= T0) & (m[1:] < T1) & (m[:-1] >> np.uint64(40) == 0xFFFFFE) & (m[:-1] & np.uint64(15) == 0))[0]
pages = {}
for i in lr.tolist(): pages.setdefault(i >> 11, []).append(i & 2047)
flt = re.compile(sys.argv[3]) if len(sys.argv) > 3 else None; seen = {}
for p, offs in pages.items():
    off = set(offs); w = m[p * 2048:p * 2048 + 2048]; nxt = {}
    for o in offs:
        v = int(w[o]); n = (v & 0x3FFF) >> 3
        if n in off and n > o: nxt[o] = (n, v >> 14)
    heads = set(nxt) - {n for n, _ in nxt.values()}
    best = []
    for h in heads:
        ch = [h]
        while ch[-1] in nxt: ch.append(nxt[ch[-1]][0])
        t = [nm(int(w[o + 1])) for o in ch]
        if any("thread_block" in x or "assert_wait" in x or "lck_mtx_sleep" in x or "Switch" in x for x in t[:7]) and len(t) > len(best): best = t
    if len(best) > 3:
        k = tuple(x for x in best); seen[k] = seen.get(k, 0) + 1
for k, n in sorted(seen.items(), key=lambda t: -len(t[0])):
    if not flt or any(flt.search(x) for x in k): print(f"-- {n} thread(s)"); print("   " + " < ".join(k))
if f != src: os.unlink(f)
