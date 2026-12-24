#!/usr/bin/env python3
"""Download what the boot needs, from Apple's and Raspberry Pi's own servers: fetch.py OUTDIR
Only the needed members of the 17 GB IPSW are read (about 210 MB, HTTP ranges)."""
import ctypes, ctypes.util, hashlib, re, struct, subprocess, sys, zlib
from pathlib import Path
IPSW = "https://updates.cdn-apple.com/2025SummerFCS/fullrestores/093-10809/CFD6DD38-DAF0-40DA-854F-31AAD1294C6F/UniversalMac_15.6.1_24G90_Restore.ipsw"
FW = "https://raw.githubusercontent.com/raspberrypi/firmware/stable/boot/"
SHA = {"kernel_raw.img": "333e6c7e8a8082f9a2cc6ce021a5664e6cdc2b5eac2f34b822886c844a6b91f8", "dt.bin": "7a21df685d4010c82dcb8f060bcc387f257d31cf3ee4f13bec9618936ba85e60", "ramdisk.bin": "fbc040474f31f927fdb07f1ad47c23e3d1593741b02751249a2b95d5ca55f708"}

def curl(*a): return subprocess.run(["curl", "-fsS", "--retry", "5", *a], check=True, stdout=subprocess.PIPE).stdout
def rng(a, b): return curl("-r", f"{a}-{b}", IPSW)
def directory():
    n = int(re.findall(rb"(?im)^content-length: *(\d+)", curl("-I", IPSW))[-1])
    t = rng(n - 70000, n - 1); i = t.rfind(b"PK\5\6"); cs, co = struct.unpack("<II", t[i + 12:i + 20]); j = t.rfind(b"PK\6\6")
    if j >= 0 and co == 0xFFFFFFFF: cs, co = struct.unpack("<QQ", t[j + 40:j + 56])
    c = rng(co, co + cs - 1); p = 0; out = {}
    while c[p:p + 4] == b"PK\1\2":
        m, = struct.unpack("<H", c[p + 10:p + 12]); csz, usz, nl, xl, cl = struct.unpack("<IIHHH", c[p + 20:p + 34]); off, = struct.unpack("<I", c[p + 42:p + 46])
        name = c[p + 46:p + 46 + nl].decode(); x = c[p + 46 + nl:p + 46 + nl + xl]; q = 0
        while q < len(x):
            h, l = struct.unpack("<HH", x[q:q + 4]); d = x[q + 4:q + 4 + l]; q += 4 + l
            if h == 1:
                v = iter(struct.unpack(f"<{len(d) // 8}Q", d[:len(d) & ~7]))
                if usz == 0xFFFFFFFF: usz = next(v)
                if csz == 0xFFFFFFFF: csz = next(v)
                if off == 0xFFFFFFFF: off = next(v)
        out[name] = (m, csz, off); p += 46 + nl + xl + cl
    return out
def member(e, tmp):
    m, csz, off = e; h = rng(off, off + 29); a, b = struct.unpack("<HH", h[26:30]); s = off + 30 + a + b
    subprocess.run(["curl", "-f", "--retry", "5", "-#", "-r", f"{s}-{s + csz - 1}", "-o", tmp, IPSW], check=True)
    d = tmp.read_bytes(); tmp.unlink(); return zlib.decompress(d, -15) if m else d
def im4p(b):
    def tlv(p):
        n = b[p + 1]; p += 2
        if n & 0x80: k = n & 0x7F; n = int.from_bytes(b[p:p + k], "big"); p += k
        return p, n
    p, _ = tlv(0); out = []
    for _ in range(4): s, n = tlv(p); out.append(b[s:s + n]); p = s + n
    d = out[3]
    if d[:3] == b"bvx":
        N = ctypes.c_size_t; o = ctypes.create_string_buffer(160 << 20)
        if sys.platform == "darwin":                     # part of macOS; 0x801 = COMPRESSION_LZFSE
            f = ctypes.CDLL("/usr/lib/libcompression.dylib").compression_decode_buffer; tail = (None, ctypes.c_int(0x801))
        else: f = ctypes.CDLL(ctypes.util.find_library("lzfse") or "liblzfse.so.1").lzfse_decode_buffer; tail = (None,)
        f.restype = N; n = f(o, N(len(o)), d, N(len(d)), *tail); d = o.raw[:n]
    return d
def main():
    o = Path(sys.argv[1]); o.mkdir(parents=True, exist_ok=True); z = None
    for out, name, raw in (("kernel_raw.img", "kernelcache.release.vma2", 0), ("dt.bin", "Firmware/all_flash/DeviceTree.vma2macosap.im4p", 0),
                           ("ramdisk.bin", "043-18242-098.dmg", 0), ("ramdisk.trustcache", "Firmware/043-18242-098.dmg.trustcache", 1)):
        if not (o / out).exists():
            z = z or directory(); print(name, flush=True); d = member(z[name], o / "part"); d = d if raw else im4p(d)
            if out in SHA and hashlib.sha256(d).hexdigest() != SHA[out]: sys.exit(f"{name}: unexpected contents")
            (o / out).write_bytes(d)
    for n in ("start4.elf", "fixup4.dat", "bcm2711-rpi-4-b.dtb", "LICENCE.broadcom"):
        if not (o / n).exists(): subprocess.run(["curl", "-fsSL", "--retry", "5", "-o", o / n, FW + n], check=True)

if __name__ == "__main__": main()
