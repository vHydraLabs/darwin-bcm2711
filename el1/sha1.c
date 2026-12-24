/* SHA-1 for the A72, called in place of corecrypto's _AccelerateCrypto_SHA1_compress. */
typedef unsigned int u32; typedef unsigned long u64;
#define ROL(x, n) ((x) << (n) | (x) >> (32 - (n)))
__attribute__((section(".text.sha1_compress"))) void sha1_compress(u32 *h, u64 blocks, const unsigned char *p) {
    u32 w[16];
    for (; blocks; blocks--, p += 64) {
        u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            u32 x, f, k;
            if (i < 16) { __asm__("ldr %w0, %1" : "=r"(x) : "m"(*(const u32 *)(p + 4 * i))); x = __builtin_bswap32(x); }
            else x = ROL(w[(i + 13) & 15] ^ w[(i + 8) & 15] ^ w[(i + 2) & 15] ^ w[i & 15], 1);
            w[i & 15] = x;
            if (i < 20) f = d ^ (b & (c ^ d)), k = 0x5a827999; else if (i < 40) f = b ^ c ^ d, k = 0x6ed9eba1;
            else if (i < 60) f = (b & c) | (d & (b | c)), k = 0x8f1bbcdc; else f = b ^ c ^ d, k = 0xca62c1d6;
            x += ROL(a, 5) + f + e + k; e = d; d = c; c = ROL(b, 30); b = a; a = x;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
}
