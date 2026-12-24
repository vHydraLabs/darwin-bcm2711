"""Run every LSE stub form on an emulated Cortex-A72 and compare it with the architectural result."""
import random, struct, sys, unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "xlate"))
from unicorn import *; from unicorn.arm64_const import *
import xlate
CODE, MEM, STK = 0x10000, 0x20000, 0x30000
X = [globals()[f"UC_ARM64_REG_X{i}"] for i in range(31)]
def sx(v, b): return v - (1 << b) if v >> b - 1 & 1 else v

class T(unittest.TestCase):
    def setUp(self):
        self.u = Uc(UC_ARCH_ARM64, UC_MODE_ARM); self.u.ctl_set_cpu_model(UC_CPU_ARM64_A72)
        for a in (CODE, MEM, STK): self.u.mem_map(a, 0x1000)
    def run_word(self, w, regs, mem, sp, nzcv):
        code = xlate.lse_stub(w); u = self.u; u.ctl_remove_cache(CODE, CODE + 0x1000)
        u.mem_write(CODE, struct.pack(f"<{len(code)}I", *code)); u.mem_write(MEM, bytes(0x1000)); u.mem_write(STK, bytes(0x1000))
        u.mem_write(MEM + 0x100, mem); u.mem_write(sp, mem) if STK <= sp < STK + 0x1000 else None
        for i, v in enumerate(regs): u.reg_write(X[i], v)
        u.reg_write(UC_ARM64_REG_SP, sp); u.reg_write(UC_ARM64_REG_NZCV, nzcv)
        u.emu_start(CODE, CODE + 4 * len(code), count=200)
        self.assertEqual(u.reg_read(UC_ARM64_REG_PC), CODE + 4 * len(code), hex(w))
        self.assertEqual(u.reg_read(UC_ARM64_REG_SP), sp); self.assertEqual(u.reg_read(UC_ARM64_REG_NZCV), nzcv, hex(w))
        return [u.reg_read(r) for r in X]
    def values(self, R, b):
        e = [0, 1, (1 << b) - 1, 1 << b - 1, (1 << b - 1) - 1]
        return R.choice(e + [R.getrandbits(b)]) | R.getrandbits(64) >> b << b & (1 << 64) - 1
    def check(self, w, kind, R):
        rs, rn, rt = w >> 16 & 31, w >> 5 & 31, w & 31; sz = w >> 30; n = 1 << sz; b = 8 * n
        if kind == "casp": n = 4 << (w >> 30 & 1); b = 8 * n
        regs = [self.values(R, b) for _ in range(31)]; sp = STK + 0x800; addr = sp if rn == 31 else MEM + 0x100
        if rn != 31: regs[rn] = addr
        g = lambda r: 0 if r == 31 else regs[r]; m = (1 << b) - 1
        mem = bytes(R.getrandbits(8) for _ in range(16)); exp = list(regs)
        if kind != "ld" and R.random() < .6 and rs != rn and rs + 1 != rn:   # make the comparison succeed often
            mem = (g(rs) & m).to_bytes(n, "little") + ((g(rs + 1) & m).to_bytes(n, "little") if kind == "casp" else b""); mem = mem.ljust(16, b"\x5a")
        old = int.from_bytes(mem[:n], "little"); s = g(rs) & m; new = None; total = n
        if kind == "ld":
            o = w >> 12 & 7
            new = s if w >> 15 & 1 else [old + s & m, old & ~s, old ^ s, old | s, old if sx(old, b) > sx(s, b) else s,
                  old if sx(old, b) < sx(s, b) else s, max(old, s), min(old, s)][o]
            if rt != 31: exp[rt] = old
        elif kind == "cas":
            new = g(rt) & m if old == s else old
            if rs != 31: exp[rs] = old
        else:
            o2 = int.from_bytes(mem[n:2 * n], "little"); total = 2 * n
            ok = old == s and o2 == g(rs + 1) & m
            new = (g(rt) & m | (g(rt + 1) & m) << b) if ok else old | o2 << b
            exp[rs] = old; 
            if rs + 1 < 31: exp[rs + 1] = o2
        got = self.run_word(w, regs, mem, sp, R.getrandbits(4) << 28)
        self.assertEqual(got, exp, f"{w:#010x} registers")
        self.assertEqual(self.u.mem_read(addr, 16), new.to_bytes(total, "little") + mem[total:], f"{w:#010x} memory")
    def test_all(self):
        R = random.Random(4); k = 0
        for sz in range(4):
            for ar in range(4):
                for op in range(9):
                    for _ in range(25):
                        rs, rn, rt = R.choice([31, *range(31)]), R.randrange(32), R.randrange(32)
                        self.check(sz << 30 | 0x38200000 | ar << 22 | rs << 16 | (8 if op == 8 else op) << 12 | rn << 5 | rt, "ld", R); k += 1
                for _ in range(100):
                    self.check(sz << 30 | 0x08A07C00 | (ar & 1) << 22 | (ar >> 1) << 15 | R.randrange(32) << 16 | R.randrange(32) << 5 | R.randrange(32), "cas", R); k += 1
        for q in (0, 1):
            for _ in range(400):
                rs, rt = R.randrange(15) * 2, R.randrange(15) * 2
                self.check(0x08207C00 | q << 30 | R.randrange(2) << 22 | R.randrange(2) << 15 | rs << 16 | R.randrange(32) << 5 | rt, "casp", R); k += 1
        print(k, "cases")
if __name__ == "__main__": unittest.main()
