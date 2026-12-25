"""Run the user-space trampolines of el2/lse.c on an emulated Cortex-A72 and compare them with the architectural result."""
import ctypes, os, random, struct, subprocess, sys, tempfile, unittest
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import test_lse_stubs as base
from unicorn.arm64_const import *
from unicorn import UC_HOOK_MEM_WRITE
base.UC_HOOK_MEM_WRITE = UC_HOOK_MEM_WRITE

so = Path(tempfile.mkdtemp()) / "lse.so"
subprocess.run(["cc", "-O2", "-Wall", "-shared", "-fPIC", HERE.parent / "el2/lse.c", "-o", so], check=True)
lib = ctypes.CDLL(str(so)); lib.lse_tramp.argtypes = [ctypes.c_uint32, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_void_p]

def tramp(w, at):
    buf = (ctypes.c_uint32 * 32)(); n = lib.lse_tramp(w, at, 0, buf)
    if not n: return None
    n = lib.lse_tramp(w, at, at + 4 * n, buf); assert n <= 20; return list(buf[:n])

class U(base.T):
    def run_word(self, w, regs, mem, sp, nzcv):
        code = tramp(w, base.CODE); self.assertIsNotNone(code, hex(w)); u = self.u; u.ctl_remove_cache(base.CODE, base.CODE + 0x1000)
        u.mem_write(base.CODE, struct.pack(f"<{len(code)}I", *code)); u.mem_write(base.MEM, bytes(0x1000)); u.mem_write(base.STK, bytes(0x1000))
        u.mem_write(base.MEM + 0x100, mem); u.mem_write(sp, mem) if base.STK <= sp < base.STK + 0x1000 else None
        for i, v in enumerate(regs): u.reg_write(base.X[i], v)
        u.reg_write(UC_ARM64_REG_SP, sp); u.reg_write(UC_ARM64_REG_NZCV, nzcv)
        writes = []; h = u.hook_add(base.UC_HOOK_MEM_WRITE, lambda uc, acc, a, size, v, d: writes.append((a, size)))
        u.emu_start(base.CODE, base.CODE + 4 * len(code), count=200); u.hook_del(h)
        target = sp if w >> 5 & 31 == 31 else base.MEM + 0x100
        self.assertTrue(writes)
        for a, size in writes:                     # only the red zone below sp and the atomic's own memory
            self.assertTrue(sp - 128 <= a and a + size <= sp or target <= a and a + size <= target + 16, f"{w:#010x} writes {a:#x}")
        self.assertEqual(u.reg_read(UC_ARM64_REG_PC), base.CODE + 4 * len(code), hex(w))
        self.assertEqual(u.reg_read(UC_ARM64_REG_SP), sp); self.assertEqual(u.reg_read(UC_ARM64_REG_NZCV), nzcv, hex(w))
        return [u.reg_read(r) for r in base.X]
    def test_rcpc(self):
        """LDAPUR and STLUR at every size and offset sign: the same as LDUR and STUR."""
        R = random.Random(7)
        for _ in range(400):
            sz, opc = R.randrange(4), R.randrange(4)
            if (sz == 3 and opc >= 2) or (sz == 2 and opc == 3): continue
            rn, rt, imm = R.randrange(31), R.randrange(32), R.randrange(-256, 256)
            w = sz << 30 | 0x19000000 | opc << 22 | (imm & 0x1ff) << 12 | rn << 5 | rt
            code = tramp(w, base.CODE); self.assertEqual(len(code), 3)
            plain = code[1] if opc == 0 else code[0]; self.assertEqual(plain >> 24 & 0x3f, 0x38); self.assertEqual(plain & 0xc0ffffff, w & 0xc0ffffff)
if __name__ == "__main__": unittest.main()
