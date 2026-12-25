/* ARMv8.0 replacements for the user-space atomics a Cortex-A72 lacks: the code of one trampoline.
 *
 * A trampoline does what one LSE or RCpc instruction did and branches back behind it. It changes only the registers
 * that instruction writes: the temporaries it needs are saved below the stack pointer, in the 128 bytes Darwin keeps
 * free there (signal frames go below them), and loaded again before it returns. NZCV is kept. */
#include <stdint.h>
typedef uint32_t u32; typedef uint64_t u64;

static u32 b_to(u64 from, u64 to) { return 0x14000000 | ((u32)((to - from) >> 2) & 0x3ffffff); }
/* stp/ldp a, b, [sp, #-16 * (slot + 1)] */
static u32 stp_sp(u32 a, u32 b, int slot) { return 0xa9000000 | (u32)(-2 * (slot + 1) & 0x7f) << 15 | b << 10 | 31 << 5 | a; }
static u32 ldp_sp(u32 a, u32 b, int slot) { return stp_sp(a, b, slot) | 1 << 22; }
static u32 cbnz(u32 sf, u32 r, int words) { return 0x35000000 | sf | ((u32)words & 0x7ffff) << 5 | r; }
static u32 orr(u32 sf, u32 d, u32 m) { return 0x2a0003e0 | sf | m << 16 | d; }  /* mov d, m */

/* `n` temporaries from x9..x17, none of them in `used` */
static int temps(u32 used, u32 *t, int n) {
    int k = 0;
    for (u32 r = 9; r < 18 && k < n; r++) if (!(used >> r & 1)) t[k++] = r;
    return k == n;
}
static u32 save(u32 *o, const u32 *t, int n) { u32 k = 0; for (int i = 0; i < n; i += 2) o[k++] = stp_sp(t[i], i + 1 < n ? t[i + 1] : 31, i / 2); return k; }
static u32 load(u32 *o, const u32 *t, int n) { u32 k = 0; for (int i = 0; i < n; i += 2) o[k++] = ldp_sp(t[i], i + 1 < n ? t[i + 1] : 31, i / 2); return k; }

/* Writes the trampoline for `w`, placed at `at`, that goes on at `back`. Returns its length in words (at most
   20), or 0 for an instruction it does not handle. */
int lse_tramp(u32 w, u64 at, u64 back, u32 *o) {
    u32 sz = w >> 30, rs = w >> 16 & 31, rn = w >> 5 & 31, rt = w & 31, n = 0, sf = sz == 3 ? 1u << 31 : 0, t[4];
    if ((w & 0x3f200c00) == 0x19000000) {                                 /* LDAPUR*, STLUR*: the plain unscaled access and a barrier */
        u32 opc = w >> 22 & 3; if ((sz == 3 && opc >= 2) || (sz == 2 && opc == 3)) return 0;
        u32 plain = (w & ~0x3f000000u) | 0x38000000;
        if (opc == 0) { o[n++] = 0xd5033bbf; o[n++] = plain; }            /* dmb ish; stur */
        else { o[n++] = plain; o[n++] = 0xd50339bf; }                     /* ldur; dmb ishld */
    } else if ((w & 0x3f200c00) == 0x38200000) {                          /* LDADD LDCLR LDEOR LDSET LD{S,U}{MAX,MIN} SWP */
        u32 o3 = w >> 15 & 1, opc = w >> 12 & 7, a = w >> 23 & 1, l = w >> 22 & 1;
        if (o3 && opc) return 0;
        if (!temps(1u << rs | 1u << rn | 1u << rt, t, 3)) return 0;
        u32 old = t[0], nw = t[1], st = t[2], top;
        n += save(o + n, t, 3); top = n;
        o[n++] = sz << 30 | 0x085f7c00 | a << 15 | rn << 5 | old;          /* ldxr/ldaxr old, [Xn] */
        if (o3) nw = rs;                                                   /* SWP stores Rs itself */
        else if (opc < 4) o[n++] = (const u32[]){0x0b000000, 0x0a200000, 0x4a000000, 0x2a000000}[opc] | sf | rs << 16 | old << 5 | nw;
        else {                                                             /* max/min: compare, with NZCV kept in st */
            o[n++] = 0xd53b4200 | st;                                      /* mrs st, nzcv */
            if (sz >= 2) {
                o[n++] = 0x6b00001f | sf | rs << 16 | old << 5;            /* cmp old, Rs */
                u32 cc = (const u32[]){12, 11, 8, 3}[opc - 4];             /* gt lt hi lo */
                o[n++] = 0x1a800000 | sf | rs << 16 | cc << 12 | old << 5 | nw;  /* csel nw, old, Rs, cc */
            } else {                                                       /* bytes and halves: extend Rs, compare with old extended */
                u32 sgn = opc < 6;
                o[n++] = (sgn ? 0x13000000 : 0x53000000) | (sz ? 0x3c00 : 0x1c00) | rs << 5 | nw;  /* {s,u}xt{b,h} nw, Rs */
                o[n++] = 0x6b20001f | old << 16 | (sgn ? 4 : 0) << 13 | sz << 13 | nw << 5;  /* cmp nw, old, {s,u}xt{b,h} */
                u32 cc = (const u32[]){11, 12, 3, 8}[opc - 4];             /* the same, operands swapped */
                o[n++] = 0x1a800000 | nw << 16 | cc << 12 | old << 5 | nw; /* csel nw, old, nw, cc */
            }
            o[n++] = 0xd51b4200 | st;                                      /* msr nzcv, st */
        }
        o[n++] = sz << 30 | 0x08007c00 | l << 15 | st << 16 | rn << 5 | nw; /* stxr/stlxr st, nw, [Xn] */
        o[n] = cbnz(0, st, (int)top - (int)n); n++;
        if (rt != 31) o[n++] = orr(sf, rt, old);
        n += load(o + n, t, 3);
    } else if ((w & 0x3fa07c00) == 0x08a07c00) {                          /* CAS */
        u32 a = w >> 22 & 1, l = w >> 15 & 1;
        if (!temps(1u << rs | 1u << rn | 1u << rt, t, 2)) return 0;
        u32 old = t[0], st = t[1], top;
        n += save(o + n, t, 2); top = n;
        o[n++] = sz << 30 | 0x085f7c00 | a << 15 | rn << 5 | old;          /* ldxr/ldaxr old, [Xn] */
        o[n++] = 0x4a000000 | sf | rs << 16 | old << 5 | st;               /* eor st, old, Rs */
        if (sz < 2) o[n++] = (sz ? 0x53003c00 : 0x53001c00) | st << 5 | st; /* only the bytes compared */
        o[n] = cbnz(sf, st, 4); n++;                                       /* different: to the clrex */
        o[n++] = sz << 30 | 0x08007c00 | l << 15 | st << 16 | rn << 5 | rt; /* stxr/stlxr st, Rt, [Xn] */
        o[n] = cbnz(0, st, (int)top - (int)n); n++;
        o[n++] = 0x14000002;                                               /* b over the clrex */
        o[n++] = 0xd5033f5f;                                               /* clrex */
        if (rs != 31) o[n++] = orr(sf, rs, old);
        n += load(o + n, t, 2);
    } else if ((w & 0xbfa07c00) == 0x08207c00) {                          /* CASP: pairs of words or doublewords */
        u32 a = w >> 22 & 1, l = w >> 15 & 1, q = w >> 30 & 1;
        if (rs & 1 || rt & 1) return 0;
        sf = q << 31;
        if (!temps(3u << rs | 1u << rn | 3u << rt, t, 4)) return 0;
        u32 o1 = t[0], o2 = t[1], x = t[2], y = t[3], top, P = 0x88000000 | q << 30;
        n += save(o + n, t, 4); top = n;
        o[n++] = P | 0x7f0000 | a << 15 | o2 << 10 | rn << 5 | o1;         /* ldxp/ldaxp o1, o2, [Xn] */
        o[n++] = 0x4a000000 | sf | rs << 16 | o1 << 5 | x;                 /* eor x, o1, Rs */
        o[n++] = 0x4a000000 | sf | (rs + 1) << 16 | o2 << 5 | y;           /* eor y, o2, Rs+1 */
        o[n++] = 0x2a000000 | sf | y << 16 | x << 5 | x;                   /* orr x, x, y */
        o[n] = cbnz(sf, x, 3); n++;
        o[n++] = P | 0x200000 | x << 16 | l << 15 | (rt + 1) << 10 | rn << 5 | rt;  /* stxp x, Rt, Rt+1, [Xn] */
        o[n++] = 0x14000002;
        o[n++] = P | 0x200000 | x << 16 | l << 15 | o2 << 10 | rn << 5 | o1;  /* different: store the old pair back, so it was read as one */
        o[n] = cbnz(0, x, (int)top - (int)n); n++;
        o[n++] = orr(sf, rs, o1); o[n++] = orr(sf, rs + 1, o2);
        n += load(o + n, t, 4);
    } else return 0;
    o[n] = b_to(at + 4 * n, back); return n + 1;
}
