/* DEFLATE (RFC 1951) decoder for the payload's chunks. Every read and write is bounds-checked: a damaged chunk is caught
 * by its CRC first, but must never be able to write outside its place. */
#include "mon.h"
#define FAST 11
typedef struct { u16 fast[1 << FAST]; u16 count[16], sym[288]; } Huff;                /* fast: symbol << 4 | length */
typedef struct { const u8 *in, *end; u64 bits; u32 n; int err; } In;
static Huff lit, dist;
#ifdef __aarch64__                                       /* unaligned is fine here: normal memory, SCTLR_EL2.A = 0 */
#define COPY8(d, s) do { u64 _t; __asm__ volatile("ldr %0, [%1]\nstr %0, [%2]" : "=&r"(_t) : "r"(s), "r"(d) : "memory"); } while (0)
#else
#define COPY8(d, s) __builtin_memmove(d, s, 8)
#endif

static void need(In *s, u32 k) { while (s->n < k) { if (s->in < s->end) s->bits |= (u64)*s->in++ << s->n; else if (s->in++ > s->end + 8) { s->err = 1; s->n = 63; return; } s->n += 8; } }
static u32 take(In *s, u32 k) { need(s, k); u32 v = s->bits & ((1u << k) - 1); s->bits >>= k; s->n -= k; return v; }

static int build(Huff *h, const u8 *len, int n) {
    u16 off[16], code = 0, next[16];
    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0; int left = 1;
    for (int i = 1; i < 16; i++) if ((left = left * 2 - h->count[i]) < 0) return 0;
    off[1] = 0; for (int i = 1; i < 15; i++) off[i + 1] = off[i] + h->count[i];
    for (int i = 0; i < n; i++) if (len[i]) h->sym[off[len[i]]++] = i;
    for (int i = 0; i < 1 << FAST; i++) h->fast[i] = 0;
    for (int i = 1; i < 16; i++) { code = (code + h->count[i - 1]) << 1; next[i] = code; }
    for (int i = 0; i < n; i++) {
        u32 l = len[i]; if (!l) continue;
        u32 c = next[l]++, r = 0; if (l > FAST) continue;
        for (u32 b = 0; b < l; b++) r |= (c >> b & 1) << (l - 1 - b);
        for (; r < 1 << FAST; r += 1u << l) h->fast[r] = i << 4 | l;
    }
    return 1;
}
static int decode(In *s, const Huff *h) {
    need(s, 15); u32 e = h->fast[s->bits & ((1 << FAST) - 1)];
    if (e) { s->bits >>= e & 15; s->n -= e & 15; return e >> 4; }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= s->bits & 1; s->bits >>= 1; s->n--;
        int c = h->count[l]; if (code - c < first) return h->sym[index + (code - first)];
        index += c; first = (first + c) << 1; code <<= 1;
    }
    s->err = 1; return -1;
}
/* Returns the number of bytes written, or ~0 for bad input. */
u64 inflate(const u8 *in, u64 inlen, u8 *out, u64 cap) {
    static const u16 lb[] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258}, db[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const u8 le[] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0}, de[] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13}, ord[] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    In s = {in, in + inlen, 0, 0, 0}; u64 o = 0; u32 last;
    do {
        last = take(&s, 1); u32 type = take(&s, 2); u8 len[320];
        if (s.err || type == 3) return ~0ULL;
        if (type == 0) {
            take(&s, s.n & 7); u32 n = take(&s, 16), c = take(&s, 16);
            if (s.err || (n ^ c) != 0xffff || o + n > cap) return ~0ULL;
            while (n--) out[o++] = take(&s, 8);
            if (s.err) return ~0ULL;
            continue;
        }
        if (type == 1) {
            int i = 0; for (; i < 144; i++) len[i] = 8; for (; i < 256; i++) len[i] = 9; for (; i < 280; i++) len[i] = 7; for (; i < 288; i++) len[i] = 8;
            build(&lit, len, 288); for (i = 0; i < 30; i++) len[i] = 5; build(&dist, len, 30);
        } else {
            u32 nl = take(&s, 5) + 257, nd = take(&s, 5) + 1, nc = take(&s, 4) + 4, i;
            if (nl > 286 || nd > 30) return ~0ULL;
            for (i = 0; i < 19; i++) len[i] = 0;
            for (i = 0; i < nc; i++) len[ord[i]] = take(&s, 3);
            if (!build(&lit, len, 19)) return ~0ULL;
            for (i = 0; i < nl + nd;) {
                int y = decode(&s, &lit); if (s.err || y < 0) return ~0ULL;
                if (y < 16) { len[i++] = y; continue; }
                u32 v = 0, r; if (y == 16) { if (!i) return ~0ULL; v = len[i - 1]; r = 3 + take(&s, 2); } else r = y == 17 ? 3 + take(&s, 3) : 11 + take(&s, 7);
                if (i + r > nl + nd) return ~0ULL;
                while (r--) len[i++] = v;
            }
            if (!build(&lit, len, nl) || !build(&dist, len + nl, nd)) return ~0ULL;
        }
        for (;;) {
            int y = decode(&s, &lit); if (s.err || y < 0) return ~0ULL;
            if (y < 256) { if (o >= cap) return ~0ULL; out[o++] = y; continue; }
            if (y == 256) break;
            if ((y -= 257) > 28) return ~0ULL;
            u32 n = lb[y] + take(&s, le[y]); int d = decode(&s, &dist); if (s.err || d < 0 || d > 29) return ~0ULL;
            u32 back = db[d] + take(&s, de[d]); if (s.err || back > o || o + n > cap) return ~0ULL;
            u8 *p = out + o, *q = p - back; o += n;
            if (back >= 8) while (n >= 8) { COPY8(p, q); p += 8; q += 8; n -= 8; }
            while (n--) *p++ = *q++;
        }
    } while (!last);
    return o;
}
