#!/usr/bin/env python3
"""Sampling profiler over the gdb port: profile.py SYMS PORT [seconds]"""
import bisect, collections, socket, subprocess, sys, time
S = sorted((int(l.split()[0], 16), l.split(None, 2)[-1].strip()) for l in open(sys.argv[1])); A = [s[0] for s in S]
M = sorted((int(l.split()[0], 16), "el2:" + l.split()[2]) for l in subprocess.run(["aarch64-linux-gnu-nm", "build/monitor.elf"], capture_output=True, text=True).stdout.splitlines() if l.split()[1] in "tT")
MA = [x[0] for x in M]
def nm(a):
    if a < 0xFFFFFE0000000000: return (M[max(0, bisect.bisect_right(MA, a) - 1)][1] + f"+{a:#x}") if a < 0x400000 else "user"
    i = bisect.bisect_right(A, a) - 1; return f"{S[i][1]}+{a - A[i]:#x}"
s = socket.create_connection(("127.0.0.1", int(sys.argv[2]))); s.settimeout(5)
def pkt(b): s.sendall(b"$" + b + b"#%02x" % (sum(b) & 255))
buf = b""
def rx():
    global buf
    while True:
        while b"#" not in buf or len(buf) < buf.index(b"#") + 3: buf += s.recv(65536)
        i = buf.index(b"$"); j = buf.index(b"#"); r = buf[i + 1:j]; buf = buf[j + 3:]; s.sendall(b"+"); return r
def cmd(b): pkt(b); return rx()
def reg(n): return int.from_bytes(bytes.fromhex(cmd(b"p%x" % n).decode()), "little")
def mem(a):
    r = cmd(b"m%x,10" % a); return None if r[:1] == b"E" or len(r) < 32 else (int.from_bytes(bytes.fromhex(r[:16].decode()), "little"), int.from_bytes(bytes.fromhex(r[16:32].decode()), "little"))
cmd(b"?"); c = collections.Counter(); st = collections.Counter(); end = time.time() + float(sys.argv[3] if len(sys.argv) > 3 else 5); n = 0
while time.time() < end:
    pc, fp, lr = reg(32), reg(29), reg(30); n += 1; c[nm(pc).split("+")[0]] += 1; t = []
    while (fp > 0xFFFFFE0000000000 or 0x80000 < fp < 0x400000) and len(t) < 9:
        m = mem(fp)
        if not m or m[0] <= fp: break
        t.append(nm(m[1])); fp = m[0]
    st[" < ".join([nm(pc), nm(lr)] + t)] += 1
    pkt(b"c"); time.sleep(0.03); s.sendall(b"\x03"); rx()
print(n, "samples"); [print(f"{v:5} {k}") for k, v in c.most_common(12)]; [print(f"{v:4} {k[:700]}") for k, v in st.most_common(6)]
pkt(b"D")
