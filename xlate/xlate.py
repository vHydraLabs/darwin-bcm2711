#!/usr/bin/env python3
"""Rewrite the macOS 15.6.1 (24G90) vma2 kernelcache for the Cortex-A72 (ARMv8.0, no crypto) of a Pi 4.

Every word of __TEXT_EXEC the A72 cannot run becomes one of:
  1:1   PAC, LDAPR, barriers and hints with an ARMv8.0 equivalent (approach from ProjectMalum, MIT)
  stub  LSE atomics: a branch to an LL/SC loop placed right behind the kernelcache
  hvc   anything else: HVC #(0x1000+i); EL2 emulates word i of the table

Outputs: kernel image, stub blob (RX, loaded at the end of the kernelcache) and HVC table (u32 count, words).
"""
from __future__ import annotations
import argparse, array, hashlib, json, os, shutil, struct, subprocess
from pathlib import Path
from patches import PATCHES, REPLACE

KC_VA = 0xFFFFFE0007004000
NOP = 0xD503201F
HVC_BASE, HVC_UNDEF = 0x1000, 0x800

def hvc(i): return 0xD4000002 | i << 5
def branch(pc, to):
    d = (to - pc) >> 2
    if not -(1 << 25) <= d < 1 << 25: raise ValueError("stub out of branch range")
    return 0x14000000 | d & 0x3FFFFFF

def one_to_one(w):
    """ARMv8.0 word with the same effect once pointer authentication is gone, or None."""
    if w in (0xD65F0BFF, 0xD65F0FFF): return 0xD65F03C0                    # RETAA/RETAB
    if w in (0xD69F0BFF, 0xD69F0FFF): return 0xD69F03E0                    # ERETAA/ERETAB
    if w & 0xFEFFF800 == 0xD61F0800: return 0xD61F0000 | w & 0x3E0         # BRAA*/BRAB*
    if w & 0xFEFFF800 == 0xD63F0800: return 0xD63F0000 | w & 0x3E0         # BLRAA*/BLRAB*
    if w & 0xFFFFC000 == 0xDAC10000 or w & 0xFFFFF800 == 0xDAC14000: return NOP
    if w & 0xFFE0FC00 == 0x9AC03000: return 0xAA1F03E0 | w & 31            # PACGA -> 0
    if w & 0x3FFFFC00 == 0x38BFC000: return w & 0xC0000000 | 0x08DFFC00 | w & 0x3FF  # LDAPR -> LDAR
    if w == 0xD50330FF: return 0xD5033FDF                                  # SB -> ISB
    if w & 0xFFFFF0FF in (0xD503405F, 0xD503409F, 0xD503403F, 0xD500409F, 0xD500407F, 0xD503307F): return NOP  # DIT TCO SSBS PAN UAO
    if w & 0xFFFFFFE0 in (0xD51B42A0, 0xD51B42C0, 0xD51B42E0, 0xD5184260, 0xD5184280): return NOP
    if w & 0xFFFFFFE0 == 0xD5384260: return 0xD2A00800 | w & 31               # MRS PAN: XNU panics unless it reads as set
    if w & 0xFFFFFFE0 in (0xD53B42A0, 0xD53B42C0, 0xD53B42E0, 0xD5384280): return 0xAA1F03E0 | w & 31
    r = w & 0xFFFFFFE0                                                     # SMPRI, SMCR, SVCR, TPIDR2: no SME here
    if r in (0xD5181280, 0xD51812C0, 0xD51B4240, 0xD51BD0A0) or w & 0xFFFFF0FF == 0xD503407F: return NOP
    if r in (0xD5381280, 0xD53812C0, 0xD53B4240, 0xD53BD0A0): return 0xAA1F03E0 | w & 31
    return None

def temps(used, n): return [r for r in range(9, 31) if r not in used and r != 18][:n]

def lse_stub(w):
    """LL/SC words equivalent to an LSE atomic, without the branch back; None if w is not one."""
    if w & 0xFFFFFFE0 == 0xD50B7520:                       # IC IVAU: XNU leaves out the data cache clean an A72 needs first
        return [0xD50B7B20 | w & 31, 0xD5033B9F, w]
    sz, rs, rn, rt = w >> 30, w >> 16 & 31, w >> 5 & 31, w & 31
    sf = 0x80000000 if sz == 3 else 0
    ORR = 0x2A0003E0 | sf
    def frame(regs):
        regs = regs + [31] * (-len(regs) % 2); n = 8 * len(regs)
        return ([0xD10003FF | n << 10] + [0xA9000000 | (i // 2 * 2) << 15 | regs[i + 1] << 10 | 31 << 5 | regs[i] for i in range(0, len(regs), 2)], n, regs)
    def restore(regs, n, late):
        """Reload every spilled register except `late`, then run the final move, then reload it."""
        out = [0xF9400000 | i << 10 | 31 << 5 | r for i, r in enumerate(regs) if r not in (31, late)]
        return out, [0xF9400000 | regs.index(late) << 10 | 31 << 5 | late, 0x910003FF | n << 10]
    def ldx(a, t, b): return sz << 30 | 0x085F7C00 | a << 15 | b << 5 | t
    def stx(l, s, t, b): return sz << 30 | 0x08007C00 | l << 15 | s << 16 | b << 5 | t

    if w & 0x3F200C00 == 0x38200000:
        a, l, o3, opc = w >> 23 & 1, w >> 22 & 1, w >> 15 & 1, w >> 12 & 7
        if o3 and opc: return None
        old, new, st = temps({rs, rn, rt}, 3)
        base = rn if rn != 31 else temps({rs, rn, rt, old, new, st}, 1)[0]
        pre, n, regs = frame([old, new, st] + ([base] if rn == 31 else []))
        if rn == 31: pre.append(0x910003E0 | n << 10 | base)
        dp = lambda op: [op | sf | rs << 16 | old << 5 | new]
        ext = {0: 0x13001C00, 1: 0x13003C00}.get(sz)
        if o3: body = [ORR | rs << 16 | new]
        elif opc < 4: body = dp((0x0B000000, 0x0A200000, 0x4A000000, 0x2A000000)[opc])
        else:
            # min/max: compare (sign/zero extended for sub-word), keeping NZCV in st
            cc = {4: 12, 5: 11, 6: 8, 7: 3}[opc]           # smax GT, smin LT, umax HI, umin LO
            body = [0xD53B4200 | st]
            if ext is None: body += [0x6B00001F | sf | rs << 16 | old << 5, 0x1A800000 | sf | rs << 16 | cc << 12 | old << 5 | new]
            else:
                u = 0x40000000 if opc >= 6 else 0
                # new = ext(rs); cmp ext(old), new
                k = (0 if opc >= 6 else 4) | sz
                body += [ext | u | rs << 5 | new, 0x6B20001F | old << 16 | k << 13 | new << 5]
                cc = {4: 11, 5: 12, 6: 3, 7: 8}[opc]       # operands swapped
                body += [0x1A800000 | new << 16 | cc << 12 | old << 5 | new]
            body += [0xD51B4200 | st]
        loop = [ldx(a, old, base)] + body + [stx(l, st, new, base)]
        loop.append(0x35000000 | (-len(loop) & 0x7FFFF) << 5 | st)
        head, tail = restore(regs, n, old)
        return pre + loop + head + ([] if rt == 31 else [ORR | old << 16 | rt]) + tail

    if w & 0x3FA07C00 == 0x08A07C00:                       # CAS
        a, l = w >> 22 & 1, w >> 15 & 1
        old, st = temps({rs, rn, rt}, 2)
        base = rn if rn != 31 else temps({rs, rn, rt, old, st}, 1)[0]
        pre, n, regs = frame([old, st] + ([base] if rn == 31 else []))
        if rn == 31: pre.append(0x910003E0 | n << 10 | base)
        loop = [ldx(a, old, base), 0x4A000000 | sf | rs << 16 | old << 5 | st]
        if sz < 2: loop.append((0x53001C00, 0x53003C00)[sz] | st << 5 | st)
        loop += [0x35000000 | sf | 4 << 5 | st, stx(l, st, rt, base)]
        loop += [0x35000000 | (-len(loop) & 0x7FFFF) << 5 | st, 0x14000002, 0xD5033F5F]   # b +2; clrex
        head, tail = restore(regs, n, old)
        return pre + loop + head + ([] if rs == 31 else [ORR | old << 16 | rs]) + tail

    if w & 0xBFA07C00 == 0x08207C00:                       # CASP
        a, l, q = w >> 22 & 1, w >> 15 & 1, w >> 30 & 1
        sf = q << 31; ORR = 0x2A0003E0 | sf
        o1, o2, x, y = temps({rs, rs + 1, rn, rt, rt + 1}, 4)
        base = rn if rn != 31 else temps({rs, rs + 1, rn, rt, rt + 1, o1, o2, x, y}, 1)[0]
        pre, n, regs = frame([o1, o2, x, y] + ([base] if rn == 31 else []))
        if rn == 31: pre.append(0x910003E0 | n << 10 | base)
        P = 0x88000000 | q << 30
        ldxp = P | 0x7F0000 | a << 15 | o2 << 10 | base << 5 | o1
        stxp = lambda r1, r2: P | 0x200000 | x << 16 | l << 15 | r2 << 10 | base << 5 | r1
        loop = [ldxp, 0x4A000000 | sf | rs << 16 | o1 << 5 | x, 0x4A000000 | sf | rs + 1 << 16 | o2 << 5 | y,
                0x2A000000 | sf | y << 16 | x << 5 | x, 0x35000000 | sf | 3 << 5 | x, stxp(rt, rt + 1), 0x14000002,
                stxp(o1, o2)]                              # failed compare: store back, which proves a single-copy read
        loop.append(0x35000000 | (-len(loop) & 0x7FFFF) << 5 | x)
        out = [0xF9400000 | i << 10 | 31 << 5 | r for i, r in enumerate(regs) if r not in (31, o1, o2)]
        out += [ORR | o1 << 16 | rs, ORR | o2 << 16 | rs + 1]
        return pre + loop + out + [0xF9400000 | 0 << 10 | 31 << 5 | o1, 0xF9400000 | 1 << 10 | 31 << 5 | o2, 0x910003FF | n << 10]
    return None

PRE = Path(__file__).resolve().parents[1] / "prebuilt"
SAVE = bool(os.environ.get("SAVE_PREBUILT"))
def known_undecodable(words):
    """The same answer without LLVM: prebuilt/ has one bit per distinct word of the 24G90 kernel, in sorted order."""
    key = hashlib.sha256(array.array("I", words).tobytes()).digest()
    if shutil.which("llvm-mc") and (SAVE or not (PRE / "undecodable.bin").exists()):
        bad = undecodable(words); bits = bytearray((len(words) + 7) // 8)
        for i, w in enumerate(words): bits[i >> 3] |= (w in bad) << (i & 7)
        if SAVE: (PRE / "undecodable.bin").write_bytes(key + bits)
        return bad
    d = (PRE / "undecodable.bin").read_bytes()
    if d[:32] != key and shutil.which("llvm-mc"): return undecodable(words)
    if d[:32] != key: raise SystemExit("prebuilt/undecodable.bin belongs to another kernel or patch set; install LLVM to compute it again")
    return {w for i, w in enumerate(words) if d[32 + (i >> 3)] >> (i & 7) & 1}

def undecodable(words):
    """Subset of `words` LLVM rejects for a Cortex-A72 without the crypto extension."""
    bad = set(); n = 4; parts = [words[i::n] for i in range(n)]; procs = []
    for p in parts:
        txt = "\n".join(" ".join(f"0x{b:02x}" for b in struct.pack("<I", w)) for w in p).encode()
        pr = subprocess.Popen(["llvm-mc", "--disassemble", "-triple=aarch64", "-mcpu=cortex-a72", "-mattr=-aes,-sha2,-crypto"],
                              stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        procs.append((p, pr, txt))
    import threading
    def run(p, pr, txt):
        err = pr.communicate(txt)[1].decode()
        for line in err.splitlines():
            if "invalid instruction encoding" in line: bad.add(p[int(line.split(":")[1]) - 1])
    ts = [threading.Thread(target=run, args=a) for a in procs]
    [t.start() for t in ts]; [t.join() for t in ts]
    return bad

CRYPTO = [(0xFFFF0C00, 0x4E280800), (0xFFE08C00, 0x5E000000), (0xFFFF0C00, 0x5E280800), (0xBFE0FC00, 0x0EE0E000), (0xFFE0F000, 0xCE608000),
          (0xFFFFFC00, 0xCEC08000), (0xFF808000, 0xCE000000), (0xFFE00000, 0xCE800000), (0x9FE0FC00, 0x0E809400)]
def emulated(w):
    """Undefined on the A72 but handled by el2/emul.c."""
    return any(w & m == v for m, v in CRYPTO) or w & 0x3F200C00 == 0x19000000 or w & 0xFF200400 == 0xF8200400 or w >> 22 == 0xD5000000 >> 22

def is_sys_hvc(w):
    """System instructions EL2 must see although an A72 can execute them."""
    if w & 0xFFC00000 != 0xD5000000: return False
    L, op0, op1, n, m, op2 = w >> 21 & 1, w >> 19 & 3, w >> 16 & 7, w >> 12 & 15, w >> 8 & 15, w >> 5 & 7
    if op0 == 1 and n == 8 and m in (1, 2, 5, 6): return True                        # TLBI outer-shareable / range
    if op0 == 1 and n == 7 and m == 8: return True                                   # AT
    if op0 == 3 and L and (op1, n) == (0, 2): return True                            # reads of TTBRx/TCR
    if op0 == 3 and L and (op1, n, m) == (0, 1, 0): return True                      # reads of SCTLR/ACTLR/CPACR
    if op0 == 3 and (op1, n, m, op2) == (0, 1, 0, 1): return True                    # ACTLR
    if op0 == 3 and L and (op1, n) == (0, 0) and m >= 4: return True                 # ID_AA64*
    if op0 == 3 and n in (11, 15): return True                                       # Apple IMPDEF
    if op0 == 3 and op1 == 0 and n == 12 and m >= 8 or op0 == 3 and (op1, n, m) == (0, 4, 6): return True  # ICC_*, PMR
    return False

def main():
    ap = argparse.ArgumentParser(); ap.add_argument("kc", type=Path); ap.add_argument("outdir", type=Path)
    a = ap.parse_args(); kc = bytearray(a.kc.read_bytes()); a.outdir.mkdir(parents=True, exist_ok=True)
    p = 32; seg = {}
    for _ in range(struct.unpack_from("<I", kc, 16)[0]):
        c, s = struct.unpack_from("<II", kc, p)
        if c == 0x19: seg[kc[p + 8:p + 24].rstrip(b"\0").decode()] = struct.unpack_from("<4Q", kc, p + 24)
        p += s
    va, _, fo, fz = seg["__TEXT_EXEC"]; stub_va = KC_VA + len(kc)
    if len(kc) & 0x3FFF: raise SystemExit("kernelcache is not page sized")
    for at, old, new, what in PATCHES:
        got, = struct.unpack_from("<I", kc, at - KC_VA)
        if got != old: raise SystemExit(f"{what}: found {got:#010x} at {at:#x}, expected {old:#010x} (not 24G90?)")
        struct.pack_into(f"<{len(new)}I", kc, at - KC_VA, *new)
    keyboard_driver(kc)
    text = array.array("I", bytes(kc[fo:fo + fz])); assert text.itemsize == 4
    uniq = sorted(set(text))
    bad = known_undecodable(uniq)
    act, table = {}, []
    for w in uniq:
        if w == 0 or w >> 16 == 0: continue                                          # padding, UDF
        r = one_to_one(w)
        if r is not None: act[w] = ("1:1", r)
        elif lse_stub(w) is not None: act[w] = ("stub", lse_stub(w))
        elif is_sys_hvc(w): act[w] = ("hvc", None)
        elif w in bad: act[w] = ("bad", None)
    hits = [i for i, w in enumerate(text) if w in act]
    # Constant tables sit between functions. A word that is neither an A72 instruction nor one we handle marks
    # its surroundings as data, and data must stay as it is.
    odd_words = {w for w in bad if (w not in act or act[w][0] == "bad") and not emulated(w)}
    odd = bytearray(w in odd_words for w in text)
    stubs = bytearray(); cnt = {"1:1": 0, "stub": 0, "hvc": 0, "data": 0}; idx = {}; census = {}
    skipped = {}
    for i in hits:
        w = text[i]; k, r = act[w]
        if k == "bad" and not emulated(w): continue
        certain = w >> 24 == 0xD5 or w in (0xD65F0BFF, 0xD65F0FFF, 0xD69F0BFF, 0xD69F0FFF) or w & 0xFFE0FC00 == 0x9AC03000
        if not certain and any(odd[max(0, i - 6):i + 7]): cnt["data"] += 1; skipped[va + 4 * i] = w; continue
        if k == "bad": k = "hvc"
        pc = va + 4 * i; cnt[k] += 1
        if k == "1:1": text[i] = r
        elif k == "stub":
            at = stub_va + len(stubs); text[i] = branch(pc, at)
            words = r + [branch(at + 4 * len(r), pc + 4)]; stubs += struct.pack(f"<{len(words)}I", *words)
        else:
            if w not in idx: idx[w] = len(table); table.append(w)
            text[i] = hvc(HVC_BASE + idx[w]); census[w >> 24] = census.get(w >> 24, 0) + 1
    kc[fo:fo + fz] = text.tobytes()

    # EL0 synchronous vector: send undefined instructions to EL2, everything else on to XNU.
    vb = find_vectors(kc, va, fo, fz)
    slot = vb + 0x400; so = slot - KC_VA; first, = struct.unpack_from("<I", kc, so)
    at = stub_va + len(stubs)
    if first >> 26 != 5: raise SystemExit(f"EL0 sync vector starts with {first:#010x}, expected a branch")
    target = slot + ((((first & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) << 2)
    hook = [0xA9BF07E0, 0xD5385200, 0xD35AFC00, 0xB5000060, 0xA8C107E0, hvc(HVC_UNDEF), 0xA8C107E0]
    hook.append(branch(at + 4 * len(hook), target)); stubs += struct.pack(f"<{len(hook)}I", *hook)
    struct.pack_into("<I", kc, so, branch(slot, at))
    code, entry = build_el1(a.outdir); stubs += bytes(-len(stubs) % 4096); lib = stub_va + len(stubs); stubs += code
    for fn, to, what in REPLACE:
        struct.pack_into("<I", kc, fn - KC_VA, branch(fn, lib + entry[to] if isinstance(to, str) else to))
    stubs = add_gpu(kc, stub_va, stubs)
    (a.outdir / "kernel.img").write_bytes(kc); (a.outdir / "stubs.bin").write_bytes(stubs)
    (a.outdir / "hvctab.bin").write_bytes(struct.pack("<I", len(table)) + struct.pack(f"<{len(table)}I", *table))
    (a.outdir / "skipped.txt").write_text("".join(f"{k:#x} {v:#010x}\n" for k, v in skipped.items()))
    print(f"vectors {vb:#x} first={first:#010x}\n{cnt}\nstubs {len(stubs)} bytes at {stub_va:#x}, hvc table {len(table)}")
    print("hvc by top byte", {hex(k): v for k, v in sorted(census.items())})

def keyboard_driver(kc):
    """Lets Apple's keyboard driver take the virtio keyboard. That driver (AppleUserHIDDrivers' "HID Keyboard Driver", a
    dext) only matches HID interfaces that have HIDDefaultBehavior, which Apple's USB HID personalities set and the virtio
    keyboard's does not: its interface got no driver and no key reached macOS (the mouse is taken by the generic
    personality, which does not ask for it). Same-length edit of the kernel's driver list: IOPersonalityPublisher, which
    only names the kext, becomes HIDDefaultBehavior = "" in the AppleVirtIOInputKeyboard personality."""
    name = b"<key>AppleVirtIOInputKeyboard</key>"; old = b"<key>IOPersonalityPublisher</key>\n\t\t\t\t\t<string>com.apple.driver.AppleVirtIO</string>"
    i = kc.find(name)
    if i < 0 or kc.find(name, i + 1) >= 0: raise SystemExit("the keyboard's driver entry is not where 24G90 has it")
    j = kc.find(old, i, i + 600)
    if j < 0: raise SystemExit("the keyboard's driver entry is not as 24G90 has it")
    new = b"<key>HIDDefaultBehavior</key>\n\t\t\t\t\t<string></string>"; kc[j:j + len(old)] = new + b" " * (len(old) - len(new))

def add_gpu(kc, stub_va, stubs):
    """gpu/kext: Malum's V3D driver, linked for a fixed place in the stub area (gpu/kext/build.sh), started from bsd_init.
    GPU=0 leaves it out. el2/mmu.c maps its data writable."""
    if not (PRE / "gpu.json").exists(): return stubs
    g = json.loads((PRE / "gpu.json").read_text()); blob = (PRE / "gpu.bin").read_bytes(); at = g["va"] - stub_va
    if at < len(stubs) or len(blob) != g["size"]: raise SystemExit(f"gpu.bin does not fit: stubs end at {len(stubs):#x}, it starts at {at:#x}")
    if os.environ.get("GPU", "1") == "0":                  # the same size, so that prebuilt/monitor.img still fits
        print("gpu: left out (GPU=0)"); return stubs + bytes(at - len(stubs) + len(blob))
    o = g["hook"] - KC_VA
    if struct.unpack_from("<I", kc, o)[0] != g["hook_was"]: raise SystemExit("bsd_init's call of IOFindBSDRoot is not where gpu.json says")
    struct.pack_into("<I", kc, o, 0x94000000 | ((g["va"] + g["entry"] - g["hook"]) >> 2 & 0x3FFFFFF))
    print(f"gpu: V3D driver at {g['va']:#x}, {len(blob):#x} bytes")
    return stubs + bytes(at - len(stubs)) + blob

def build_el1(out):
    """Compile el1/*.c into one position-independent blob; returns it with the offsets of its functions."""
    src = sorted((Path(__file__).resolve().parents[1] / "el1").glob("*.c")); elf = out / "el1.elf"; X = "aarch64-linux-gnu-"
    if not shutil.which(X + "gcc"): return (PRE / "el1.bin").read_bytes(), json.loads((PRE / "el1.json").read_text())
    subprocess.run([X + "gcc", "-O2", "-Wall", "-ffreestanding", "-nostdlib", "-fPIC", "-static", "-ffixed-x18", "-mgeneral-regs-only", "-mcpu=cortex-a72",
                    "-mno-outline-atomics", "-fno-stack-protector", "-Wl,-Ttext=0,--build-id=none,-e,0", *src, "-o", elf], check=True)
    if b" U " in subprocess.run([X + "nm", elf], capture_output=True, check=True).stdout: raise SystemExit("el1: undefined symbol")
    subprocess.run([X + "objcopy", "-O", "binary", "-j", ".text", "-j", ".rodata", elf, out / "el1.bin"], check=True)
    names = subprocess.run([X + "nm", elf], capture_output=True, text=True, check=True).stdout.split("\n")
    code, entry = (out / "el1.bin").read_bytes(), {l.split()[2]: int(l.split()[0], 16) for l in names if " T " in l}
    if SAVE: (PRE / "el1.bin").write_bytes(code); (PRE / "el1.json").write_text(json.dumps(entry) + "\n")
    return code, entry

def find_vectors(kc, va, fo, fz):
    """ExceptionVectorsBase: the adrp/add x0 right before `add x0,x0,x22; sub x0,x0,x23; msr vbar_el1,x0`."""
    seq = struct.pack("<3I", 0x8B160000, 0xCB170000, 0xD518C000); o = kc.find(seq, fo, fo + fz)
    if o < 0: raise SystemExit("vector setup not found")
    adrp, add = struct.unpack_from("<2I", kc, o - 8); pc = va + o - 8 - fo
    imm = (adrp >> 5 & 0x7FFFF) << 2 | adrp >> 29 & 3; imm -= (imm & 1 << 20) << 1
    return (pc & ~0xFFF) + (imm << 12) + (add >> 10 & 0xFFF)

if __name__ == "__main__": main()
