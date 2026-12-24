#!/usr/bin/env python3
"""Attach to QEMU's gdb port, sample the CPUs and name the kernel functions: where.py SYMS [port] [samples]"""
import bisect, re, subprocess, sys
syms = []
for l in open(sys.argv[1]):
    p = l.split(None, 2); syms.append((int(p[0], 16), p[-1].strip()))
syms.sort(); addrs = [s[0] for s in syms]
def name(a):
    i = bisect.bisect_right(addrs, a) - 1
    return f"{syms[i][1]}+{a - addrs[i]:#x}" if i >= 0 and a >= 0xfffffe0000000000 else ""
port = sys.argv[2] if len(sys.argv) > 2 else "1234"; n = int(sys.argv[3]) if len(sys.argv) > 3 else 1
one = ["info registers pc sp x29 x30 cpsr ELR_EL1 ESR_EL1 FAR_EL1", "x/6i $pc-8"] + [f"p/x *(unsigned long[2]*){'*' * 0}($x29)" for _ in range(1)]
bt = "set $f=$x29\\nset $i=0\\nwhile $i<14 && $f>0xfffffe0000000000\\nprintf \"  bt %#lx\\\\n\", *(unsigned long*)($f+8)\\nset $f=*(unsigned long*)$f\\nset $i=$i+1\\nend"
cmds = ["set pagination off", "set confirm off", "set architecture aarch64", f"target remote :{port}"]
script = "\n".join(cmds) + "\n"
for i in range(n):
    script += "\n".join(one[:2]) + "\n" + bt.replace("\\n", "\n").replace('\\\n"', '\\n"') + "\n"
    if i < n - 1: script += "python\nimport threading,time\nthreading.Timer(0.5, lambda: gdb.post_event(lambda: gdb.execute('interrupt'))).start()\nend\ncontinue\n"
script += "detach\n"
f = "/tmp/where.gdb"; open(f, "w").write(script)
out = subprocess.run(["gdb-multiarch", "-q", "-batch", "-x", f], capture_output=True, text=True, timeout=40).stdout
for l in out.splitlines():
    m = re.search(r"0xfffffe[0-9a-f]{10}", l); print(l, "  <" + name(int(m[0], 16)) + ">" if m else "")
