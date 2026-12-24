#!/usr/bin/env python3
"""Stop at XNU's first panic_trap_to_debugger (24G90) and print the panic text: panicmsg.py SYMS [port]"""
import bisect, re, subprocess, sys
S = sorted((int(l.split()[0], 16), l.split(None, 2)[-1].strip()) for l in open(sys.argv[1])); A = [s[0] for s in S]
nm = lambda a: S[bisect.bisect_right(A, a) - 1][1] + f"+{a - A[bisect.bisect_right(A, a) - 1]:#x}"
g = f"""set pagination off
set confirm off
set architecture aarch64
target remote :{sys.argv[2] if len(sys.argv) > 2 else 1234}
hbreak *0xfffffe0007dd0b54
continue
x/s $x0
x/8gx *(unsigned long*)$x1
set $f=$x29
set $i=0
while $i<14 && $f>0xfffffe0000000000
printf "bt %#lx\\n", *(unsigned long*)($f+8)
set $f=*(unsigned long*)$f
set $i=$i+1
end
info registers x0 x1 x2 x3 sp ESR_EL1 FAR_EL1 ELR_EL1 SPSR_EL1
detach
"""
open("/tmp/panic.gdb", "w").write(g)
r = subprocess.run(["timeout", "50", "gdb-multiarch", "-q", "-batch", "-x", "/tmp/panic.gdb"], capture_output=True, text=True, errors="replace")
KC = open("build/kernel.img", "rb").read()
def cstr(a):
    o = a - 0xfffffe0007004000
    return KC[o:KC.index(b"\0", o)][:300].decode("utf-8", "replace") if 0 <= o < len(KC) else None
for l in (r.stdout + r.stderr).splitlines():
    if l.startswith(('The target', 'warning', 'determining', '0x00000', 'Hardware', 'Thread')) or not l.strip(): continue
    for h in re.findall(r'0xfffffe[0-9a-f]{10}', l):
        t = cstr(int(h, 16))
        if t and len(t) > 3 and t.isprintable(): print('   str', h, repr(t))
    m = re.match(r"bt (0x\w+)", l); print(l, nm(int(m[1], 16)) if m else "")
