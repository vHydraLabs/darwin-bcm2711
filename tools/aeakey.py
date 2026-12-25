#!/usr/bin/env python3
"""The key of an encrypted image (AEA1, profile 1) in Apple's IPSW, with nothing but the standard library.

Apple publishes each image's private key at the URL named in the image's header. That key opens the HPKE message in the
header (P-256, HKDF-SHA256, AES-256-GCM), which holds the image key. Pure Python because a stock macOS has neither the
cryptography package nor an OpenSSL with these commands; one P-256 multiplication and two AES blocks take well under a
second. The key goes to Apple's own decryption tool, /usr/bin/aea, or to system.py on Linux.

  aeakey.py HEADER_FILE        prints the key in base64 (HEADER_FILE: the first 64 KB of the image)"""
import base64, hashlib, hmac, json, struct, subprocess, sys

# --- P-256 ---------------------------------------------------------------------------------------------------------
P = 2**256 - 2**224 + 2**192 + 2**96 - 1
N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
G = (0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296, 0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5)
B = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B

def _add(p, q):
    if p is None: return q
    if q is None: return p
    (x1, y1), (x2, y2) = p, q
    if x1 == x2:
        if (y1 + y2) % P == 0: return None
        l = (3 * x1 * x1 - 3) * pow(2 * y1, -1, P) % P
    else: l = (y2 - y1) * pow(x2 - x1, -1, P) % P
    x = (l * l - x1 - x2) % P; return x, (l * (x1 - x) - y1) % P

def mul(k, pt):
    r = None
    for bit in bin(k)[2:]:
        r = _add(r, r)
        if bit == "1": r = _add(r, pt)
    return r

def point(b):
    assert len(b) == 65 and b[0] == 4, "not an uncompressed P-256 point"
    x, y = int.from_bytes(b[1:33], "big"), int.from_bytes(b[33:], "big")
    assert (y * y - x ** 3 + 3 * x - B) % P == 0, "not on the curve"; return x, y

def raw(pt): return b"\4" + pt[0].to_bytes(32, "big") + pt[1].to_bytes(32, "big")

def private_key(pem):
    """The 32-byte scalar of a PKCS#8 (or SEC1) PEM key, or of a bare base64 or raw scalar."""
    t = pem.strip()
    if t.startswith(b"-----"): t = base64.b64decode(b"".join(l for l in t.splitlines() if not l.startswith(b"-----")))
    elif len(t) != 32: t = base64.b64decode(t)
    if len(t) == 32: return int.from_bytes(t, "big")
    def scalar(b):                                       # the first 32-byte OCTET STRING, at any depth
        p = 0
        while p < len(b):
            tag = b[p]; n = b[p + 1]; q = p + 2
            if n & 0x80: k = n & 0x7F; n = int.from_bytes(b[q:q + k], "big"); q += k
            if tag == 0x04 and n == 32: return int.from_bytes(b[q:q + n], "big")
            if tag in (0x30, 0x04, 0xA0, 0xA1):
                r = scalar(b[q:q + n])
                if r is not None: return r
            p = q + n
        return None
    d = scalar(t); assert d and 0 < d < N, "no P-256 private key in this file"; return d

# --- AES-256 (encryption only: CTR and GCM need no more) --------------------------------------------------------------
def _sbox():
    s, p, q = [0] * 256, 1, 1
    while True:
        p = p ^ (p << 1) ^ (0x1B if p & 0x80 else 0); p &= 0xFF
        q ^= q << 1; q ^= q << 2; q ^= q << 4; q &= 0xFF
        if q & 0x80: q ^= 0x09
        x = q ^ (q << 1 | q >> 7) ^ (q << 2 | q >> 6) ^ (q << 3 | q >> 5) ^ (q << 4 | q >> 4)
        s[p] = (x ^ 0x63) & 0xFF
        if p == 1: break
    s[0] = 0x63; return s
SBOX = _sbox()
def _xt(a): return (a << 1 ^ (0x1B if a & 0x80 else 0)) & 0xFF

def aes_block(key, block):
    w = [list(key[i:i + 4]) for i in range(0, 32, 4)]; rc = 1
    for i in range(8, 60):
        t = list(w[i - 1])
        if i % 8 == 0: t = [SBOX[b] for b in t[1:] + t[:1]]; t[0] ^= rc; rc = _xt(rc)
        elif i % 8 == 4: t = [SBOX[b] for b in t]
        w.append([a ^ b for a, b in zip(w[i - 8], t)])
    s = [b ^ k for b, k in zip(block, sum(w[0:4], []))]
    for r in range(1, 15):
        s = [SBOX[b] for b in s]
        s = [s[(i + 4 * (i % 4)) % 16] for i in range(16)]       # shift rows (column-major state)
        if r < 14:
            m = []
            for c in range(4):
                a = s[4 * c:4 * c + 4]; t = a[0] ^ a[1] ^ a[2] ^ a[3]
                m += [a[j] ^ t ^ _xt(a[j] ^ a[(j + 1) % 4]) for j in range(4)]
            s = m
        s = [b ^ k for b, k in zip(s, sum(w[4 * r:4 * r + 4], []))]
    return bytes(s)

def gcm_open(key, nonce, sealed):
    """AES-256-GCM with a 96-bit nonce and no additional data; raises if the tag does not match."""
    ct, tag = sealed[:-16], sealed[-16:]; h = int.from_bytes(aes_block(key, bytes(16)), "big")
    def gmul(x, y):
        z = 0
        for i in range(127, -1, -1):
            if x >> i & 1: z ^= y
            y = y >> 1 ^ (0xE1 << 120) if y & 1 else y >> 1
        return z
    y = 0; data = ct + bytes(-len(ct) % 16) + struct.pack(">QQ", 0, 8 * len(ct))
    for i in range(0, len(data), 16): y = gmul(y ^ int.from_bytes(data[i:i + 16], "big"), h)
    if (y ^ int.from_bytes(aes_block(key, nonce + b"\0\0\0\1"), "big")).to_bytes(16, "big") != tag: raise ValueError("the image key did not authenticate")
    out = b""
    for i in range(0, len(ct), 16): out += bytes(a ^ b for a, b in zip(ct[i:i + 16], aes_block(key, nonce + struct.pack(">I", 2 + i // 16))))
    return out

# --- HPKE (RFC 9180), base mode, suite P-256 / HKDF-SHA256 / AES-256-GCM: what key.py did with the cryptography package
def _extract(salt, ikm): return hmac.new(salt or bytes(32), ikm, "sha256").digest()
def _expand(prk, info, n):
    o = t = b""; i = 1
    while len(o) < n: t = hmac.new(prk, t + info + bytes([i]), "sha256").digest(); o += t; i += 1
    return o[:n]

def hpke_open(d, enc, ct):
    pk_r = raw(mul(d, G)); dh = mul(d, point(enc))[0].to_bytes(32, "big")
    lx = lambda su, salt, lab, ikm: _extract(salt, b"HPKE-v1" + su + lab + ikm)
    le = lambda su, prk, lab, info, n: _expand(prk, struct.pack(">H", n) + b"HPKE-v1" + su + lab + info, n)
    ks = b"KEM" + struct.pack(">H", 16); ss = le(ks, lx(ks, b"", b"eae_prk", dh), b"shared_secret", enc + pk_r, 32)
    su = b"HPKE" + struct.pack(">HHH", 16, 1, 2); ctx = b"\0" + lx(su, b"", b"psk_id_hash", b"") + lx(su, b"", b"info_hash", b""); sec = lx(su, ss, b"secret", b"")
    return gcm_open(le(su, sec, b"key", ctx, 32), le(su, sec, b"base_nonce", ctx, 12), ct)

def fields(header):
    """The authentication data of an AEA1 header: a dict of name -> bytes."""
    assert header[:4] == b"AEA1", "not an encrypted Apple image"; n, = struct.unpack_from("<I", header, 8); ad = header[12:12 + n]; f = {}; p = 0
    while p < n: l, = struct.unpack_from("<I", ad, p); k, v = ad[p + 4:p + l].split(b"\0", 1); f[k.decode()] = v; p += l
    return f

def key(header, fetch=lambda url: subprocess.run(["curl", "-fsSL", "--retry", "5", url], check=True, stdout=subprocess.PIPE).stdout):
    f = fields(header); r = json.loads(f["com.apple.wkms.fcs-response"])
    return hpke_open(private_key(fetch(f["com.apple.wkms.fcs-key-url"].decode())), base64.b64decode(r["enc-request"]), base64.b64decode(r["wrapped-key"]))

if __name__ == "__main__":
    print(base64.b64encode(key(open(sys.argv[1], "rb").read(1 << 16))).decode())
