/* AppleVPKeyStore _hw_crypt without an AES engine or Secure Enclave: AES-256-CBC with a fixed key.
 * SECURITY: the key is public, so keybags on this machine are not tied to the hardware (same trade-off as ProjectMalum). */
typedef unsigned char u8; typedef unsigned int u32; typedef unsigned long u64;
#define S static __attribute__((noinline))
static inline u8 xt(u8 a) { return a << 1 ^ (a >> 7) * 0x1b; }
S void tables(u8 *s, u8 *inv) {
    u8 p = 1, q = 1;
    do {
        p ^= xt(p); q ^= q << 1; q ^= q << 2; q ^= q << 4; if (q & 0x80) q ^= 9;
        u8 x = q ^ (u8)(q << 1 | q >> 7) ^ (u8)(q << 2 | q >> 6) ^ (u8)(q << 3 | q >> 5) ^ (u8)(q << 4 | q >> 4) ^ 0x63;
        s[p] = x; inv[x] = p;
    } while (p != 1);
    s[0] = 0x63; inv[0x63] = 0;
}
S void expand(u8 *w, const u8 *key, const u8 *s) {
    u8 rc = 1;
    for (int i = 0; i < 32; i++) w[i] = key[i];
    for (int i = 32; i < 240; i += 4) {
        u8 t[4] = {w[i - 4], w[i - 3], w[i - 2], w[i - 1]};
        if (i % 32 == 0) { u8 a = t[0]; t[0] = s[t[1]] ^ rc; t[1] = s[t[2]]; t[2] = s[t[3]]; t[3] = s[a]; rc = xt(rc); }
        else if (i % 32 == 16) for (int j = 0; j < 4; j++) t[j] = s[t[j]];
        for (int j = 0; j < 4; j++) w[i + j] = w[i - 32 + j] ^ t[j];
    }
}
S void enc(u8 *b, const u8 *w, const u8 *s) {
    u8 t[16];
    for (int i = 0; i < 16; i++) b[i] ^= w[i];
    for (int r = 1; r < 15; r++) {
        for (int i = 0; i < 16; i++) t[i] = s[b[(i + 4 * (i & 3)) & 15]];
        for (int c = 0; c < 16; c += 4) {
            u8 *x = t + c, a = x[0] ^ x[1] ^ x[2] ^ x[3], f = x[0];
            for (int j = 0; j < 4; j++) b[c + j] = (r == 14 ? x[j] : (u8)(x[j] ^ a ^ xt(x[j] ^ (j == 3 ? f : x[j + 1])))) ^ w[16 * r + c + j];
        }
    }
}
S void dec(u8 *b, const u8 *w, const u8 *inv) {
    u8 t[16];
    for (int i = 0; i < 16; i++) b[i] ^= w[224 + i];
    for (int r = 13; r >= 0; r--) {
        for (int i = 0; i < 16; i++) t[i] = inv[b[(i - 4 * (i & 3)) & 15]] ^ w[16 * r + ((i) & 15)];
        for (int c = 0; c < 16; c += 4) {
            u8 *x = t + c;
            if (r) { u8 u = xt(xt(x[0] ^ x[2])), v = xt(xt(x[1] ^ x[3])); x[0] ^= u; x[1] ^= v; x[2] ^= u; x[3] ^= v; }
            u8 a = x[0] ^ x[1] ^ x[2] ^ x[3], f = x[0];
            for (int j = 0; j < 4; j++) b[c + j] = r ? (u8)(x[j] ^ a ^ xt(x[j] ^ (j == 3 ? f : x[j + 1]))) : x[j];
        }
    }
}
/* Apple's signature: returns 1 on success; `plain` and `cipher` keep their place in both directions. */
u32 hw_crypt(u32 encrypt, const u8 *iv, u8 *plain, u8 *cipher, u32 len) {
    u8 s[256], inv[256], w[240], c[16], b[16], n[16];
    static const u8 key[32] = "malum-pi4 public BCM2711 AKS key";
    if (len & 15) return 0;
    tables(s, inv); expand(w, key, s);
    for (int i = 0; i < 16; i++) c[i] = iv ? iv[i] : 0;
    for (u32 o = 0; o < len; o += 16) {
        if (encrypt) { for (int i = 0; i < 16; i++) c[i] ^= plain[o + i]; enc(c, w, s); for (int i = 0; i < 16; i++) cipher[o + i] = c[i]; }
        else {
            for (int i = 0; i < 16; i++) b[i] = n[i] = cipher[o + i];
            dec(b, w, inv); for (int i = 0; i < 16; i++) { plain[o + i] = b[i] ^ c[i]; c[i] = n[i]; }
        }
    }
    return 1;
}
