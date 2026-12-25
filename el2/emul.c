/* Instructions the kernel or a program uses and a BCM2711 Cortex-A72 lacks. */
#include "mon.h"
#define SR(op0, op1, n, m, op2) (((op0) & 1) << 14 | (op1) << 11 | (n) << 7 | (m) << 3 | (op2))
typedef union { u64 d[2]; u32 s[4]; u16 h[8]; u8 b[16]; } Q;
static u64 X(Frame *f, u32 r) { return r == 31 ? 0 : f->x[r]; }
static void setX(Frame *f, u32 r, u64 v) { if (r != 31) f->x[r] = v; }
static int sp_is_el1(int el0, u64 spsr) { return !el0 && spsr & 1; }
static u64 XSP(Frame *f, u32 r, int el0, u64 spsr) { return r != 31 ? f->x[r] : sp_is_el1(el0, spsr) ? RD(sp_el1) : RD(sp_el0); }
static u64 rol64(u64 v, int n) { return n ? v << n | v >> (64 - n) : v; }
static u32 ror32(u32 v, int n) { return v >> n | v << (32 - n); }
static u64 ror64(u64 v, int n) { return v >> n | v << (64 - n); }
static s64 sext(u64 v, int bits) { return (s64)(v << (64 - bits)) >> (64 - bits); }

/* ---- memory ---- */
static void *ptr(Frame *f, u64 va, int write, int el0, u64 pc, u64 spsr, int *aborted) {
    u32 fsc = 0; u64 pa = guest_va(va, write, el0, &fsc);
    if (!pa) { inject_abort(f, 0x24, (write ? 1 << 6 : 0) | fsc, va, pc, spsr); *aborted = 1; return 0; }
    return (void *)pa;
}
#define ATOMIC(T, ST) static u64 rmw_##T(volatile T *p, u32 op, u64 a) { \
    T o = __atomic_load_n(p, __ATOMIC_RELAXED), n; \
    do { switch (op) { case 0: n = o + (T)a; break; case 1: n = o & ~(T)a; break; case 2: n = o ^ (T)a; break; case 3: n = o | (T)a; break; \
        case 4: n = (ST)o > (ST)a ? o : (T)a; break; case 5: n = (ST)o < (ST)a ? o : (T)a; break; \
        case 6: n = o > (T)a ? o : (T)a; break; case 7: n = o < (T)a ? o : (T)a; break; default: n = (T)a; } \
    } while (!__atomic_compare_exchange_n(p, &o, n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)); return o; } \
    static u64 cas_##T(volatile T *p, u64 e, u64 n) { T o = (T)e; __atomic_compare_exchange_n(p, &o, (T)n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return o; }
ATOMIC(u8, signed char) ATOMIC(u16, short) ATOMIC(u32, int) ATOMIC(u64, s64)

static int atomics(Frame *f, u32 w, int el0, u64 pc, u64 spsr) {
    u32 sz = w >> 30, rs = w >> 16 & 31, rn = w >> 5 & 31, rt = w & 31; int ab = 0;
    u64 va = XSP(f, rn, el0, spsr);
    if ((w & 0x3f200c00) == 0x38200000) {
        u32 op = w >> 12 & 7, o3 = w >> 15 & 1; if (o3 && op) return 0;
        void *p = ptr(f, va, 1, el0, pc, spsr, &ab); if (ab) return 2;
        if ((u64)p & ((1u << sz) - 1)) { inject_abort(f, 0x24, 0x21 | 1 << 6, va, pc, spsr); return 2; }
        u64 a = X(f, rs); if (o3) op = 8;
        setX(f, rt, sz == 0 ? rmw_u8(p, op, a) : sz == 1 ? rmw_u16(p, op, a) : sz == 2 ? rmw_u32(p, op, a) : rmw_u64(p, op, a)); return 1;
    }
    if ((w & 0x3fa07c00) == 0x08a07c00) {
        void *p = ptr(f, va, 1, el0, pc, spsr, &ab); if (ab) return 2;
        if ((u64)p & ((1u << sz) - 1)) { inject_abort(f, 0x24, 0x21 | 1 << 6, va, pc, spsr); return 2; }
        u64 e = X(f, rs), n = X(f, rt);
        setX(f, rs, sz == 0 ? cas_u8(p, e, n) : sz == 1 ? cas_u16(p, e, n) : sz == 2 ? cas_u32(p, e, n) : cas_u64(p, e, n)); return 1;
    }
    if ((w & 0xbfa07c00) == 0x08207c00) {
        if (rs & 1 || rt & 1) return 0;
        void *p = ptr(f, va, 1, el0, pc, spsr, &ab); if (ab) return 2;
        int q = w >> 30 & 1;
        if ((u64)p & (q ? 15 : 7)) { inject_abort(f, 0x24, 0x21 | 1 << 6, va, pc, spsr); return 2; }
        u64 e0 = X(f, rs), e1 = X(f, rs + 1), n0 = X(f, rt), n1 = X(f, rt + 1), o0, o1; u32 st;
        if (!q) { u64 o = cas_u64(p, (e0 & 0xffffffff) | e1 << 32, (n0 & 0xffffffff) | n1 << 32); setX(f, rs, (u32)o); setX(f, rs + 1, o >> 32); return 1; }
        do {
            __asm__ volatile("ldaxp %0, %1, %2" : "=&r"(o0), "=&r"(o1) : "Q"(*(Q *)p));
            int same = o0 == e0 && o1 == e1; u64 a = same ? n0 : o0, b = same ? n1 : o1;
            __asm__ volatile("stlxp %w0, %2, %3, %1" : "=&r"(st), "=Q"(*(Q *)p) : "r"(a), "r"(b));
        } while (st);
        setX(f, rs, o0); setX(f, rs + 1, o1); return 1;
    }
    if ((w & 0x3ffffc00) == 0x38bfc000 || (w & 0x3f200c00) == 0x19000000) { /* LDAPR, LDAPUR*, STLUR* */
        u32 opc = w >> 22 & 3; if ((w & 0x3f200c00) == 0x19000000) va += sext(w >> 12 & 0x1ff, 9); else opc = 1;
        int wr = opc == 0; u8 *p = ptr(f, va, wr, el0, pc, spsr, &ab); if (ab) return 2;
        u32 n = 1u << sz; if ((va & 4095) + n > 4096) return 0;
        __asm__ volatile("dmb ish");
        if (wr) { u64 v = X(f, rt); if (!((u64)p & (n - 1))) { if (sz == 3) *(volatile u64 *)p = v; else if (sz == 2) *(volatile u32 *)p = v; else if (sz == 1) *(volatile u16 *)p = v; else *p = v; } else for (u32 i = 0; i < n; i++) p[i] = v >> 8 * i; }
        else {
            u64 v = 0; if (!((u64)p & (n - 1))) v = sz == 3 ? *(volatile u64 *)p : sz == 2 ? *(volatile u32 *)p : sz == 1 ? *(volatile u16 *)p : *p; else for (u32 i = 0; i < n; i++) v |= (u64)p[i] << 8 * i;
            if (opc >= 2) { v = sext(v, 8 << sz); if (opc == 3) v &= 0xffffffff; }
            setX(f, rt, v);
        }
        __asm__ volatile("dmb ish"); return 1;
    }
    if ((w & 0xff200400) == 0xf8200400) { /* LDRAA/LDRAB */
        u64 a = va + (sext((w >> 22 & 1) << 9 | (w >> 12 & 0x1ff), 10) << 3); u64 *p = ptr(f, a, 0, el0, pc, spsr, &ab); if (ab) return 2;
        u64 v = *p; if (w >> 11 & 1) { if (rn == 31) { if (sp_is_el1(el0, spsr)) WR(sp_el1, a); else WR(sp_el0, a); } else f->x[rn] = a; }
        setX(f, rt, v); return 1;
    }
    return 0;
}

/* ---- pointer authentication: same-size rewrites for a whole user page (ProjectMalum's approach) ---- */
static u32 one_to_one(u32 w) {
    if (w == 0xd65f0bff || w == 0xd65f0fff) return 0xd65f03c0;
    if ((w & 0xfefff800) == 0xd61f0800) return 0xd61f0000 | (w & 0x3e0);
    if ((w & 0xfefff800) == 0xd63f0800) return 0xd63f0000 | (w & 0x3e0);
    if ((w & 0xffffc000) == 0xdac10000 || (w & 0xfffff800) == 0xdac14000) return 0xd503201f;
    if ((w & 0xffe0fc00) == 0x9ac03000) return 0xaa1f03e0 | (w & 31);
    if ((w & 0x3ffffc00) == 0x38bfc000) return (w & 0xc0000000) | 0x08dffc00 | (w & 0x3ff);
    if (w == 0xd50330ff) return 0xd5033fdf;
    if ((w & 0xfffff0ff) == 0xd503405f || (w & 0xfffff0ff) == 0xd503409f || (w & 0xfffff0ff) == 0xd503403f) return 0xd503201f;
    if ((w & 0xffffffe0) == 0xd51b42a0 || (w & 0xffffffe0) == 0xd51b42c0 || (w & 0xffffffe0) == 0xd51b42e0) return 0xd503201f;
    if ((w & 0xffffffe0) == 0xd53b42a0 || (w & 0xffffffe0) == 0xd53b42c0 || (w & 0xffffffe0) == 0xd53b42e0) return 0xaa1f03e0 | (w & 31);
    if ((w & 0xffffffe0) == 0xd53be0c0) return 0xd53be040 | (w & 31); /* CNTVCTSS */
    if ((w & 0xffffffe0) == 0xd53be0a0) return 0xd53be020 | (w & 31);
    return 0;
}
/* ---- changes to Apple's user code, made on the page in memory after its signature was checked ----
   Each entry finds its place by the offset in the page and by the old words, so another build is left alone. A page is
   changed when it first traps; if that is the return of the very function being changed (ret), its result is corrected too. */
static const struct { u32 at, n; u32 from[8], to[8]; const char *what; u32 ret; u64 x0, new_x0; } upatch[] = {
    /* SkyLight's WSSystemCanCompositeWithMetal waits 30 s for a Metal device and then aborts WindowServer. It now waits
       1 s and returns without setting its flag, which is how SkyLight chooses its software compositor. A GPU driver
       that is there in time is still used. */
    {0x230, 8, {0xd2958001, 0xf2bf8461, 0xf2c000c1, 0xd2800000, 0x9401bbda, 0xaa0003e1, 0xaa1303e0, 0x9401bb9f}, {0xd2994001, 0xf2a77341, 0xd503201f, 0xd2800000, 0x9401bbda, 0xaa0003e1, 0xaa1303e0, 0x9401bb9f}, 0, 0, 0, 0},
    {0x25c, 8, {0xb5000275, 0x52800028, 0xd032b5a9, 0x39342128, 0xf9401fe0, 0x9401b7c2, 0xaa1403e0, 0x9401be10}, {0xb5000095, 0x52800028, 0xd032b5a9, 0x39342128, 0xf9401fe0, 0x9401b7c2, 0xaa1403e0, 0x9401be10}, "WindowServer: software compositor when there is no Metal device", 0, 0, 0},
    /* QuartzCore's framebuffer_pixel_format picks half floats (RGhA) for the chip number of a virtual machine, which is
       ours. Its software renderer cannot draw on those: BGRA. */
    {0x7d4, 8, {0xaa0003f4, 0x528d0833, 0x72aa48f3, 0x97f98bd0, 0x1e2e1001, 0x1e212000, 0x5400012d, 0xf9415a88}, {0xaa0003f4, 0x528a4833, 0x72a848f3, 0x97f98bd0, 0x1e2e1001, 0x1e212000, 0x5400012d, 0xf9415a88}, "WindowServer: BGRA pictures", 0x998, 0x52476841, 0x42475241},
    /* TCC's TCCAccessPreflight asks tccd and waits. Every window client asks it in SLSInitialize, and at boot tccd is still
       waiting for opendirectoryd, so loginwindow never draws. Here it answers "granted" (0) without asking. */
    {0x394, 8, {0xaa1403e1, 0x97fffb33, 0xaa1403e0, 0x940066f6, 0xf9402fe8, 0xb9401913, 0x910143e0, 0x52800101}, {0xaa1403e1, 0xd503201f, 0xaa1403e0, 0x940066f6, 0xf9402fe8, 0xb9401913, 0x910143e0, 0x52800101}, 0, 0, 0, 0},
    {0x3a4, 8, {0xf9402fe8, 0xb9401913, 0x910143e0, 0x52800101, 0x9400678d, 0xf85c83a8, 0xd030da69, 0xf9403929}, {0xf9402fe8, 0x52800013, 0x910143e0, 0x52800101, 0x9400678d, 0xf85c83a8, 0xd030da69, 0xf9403929}, "TCC: preflight answers granted without tccd", 0, 0, 0},
    /* The same for TCCAccessPreflightWithAuditToken, which WindowServer asks before it lets a client watch events. */
    {0x9e4, 8, {0xaa1403e1, 0x97ffe19f, 0xaa1403e0, 0x94004d62, 0xf94033e8, 0xb9401913, 0x910163e0, 0x52800101}, {0xaa1403e1, 0xd503201f, 0xaa1403e0, 0x94004d62, 0xf94033e8, 0xb9401913, 0x910163e0, 0x52800101}, 0, 0, 0, 0},
    {0x9f4, 8, {0xf94033e8, 0xb9401913, 0x910163e0, 0x52800101, 0x94004df9, 0xf85c83a8, 0x9030da49, 0xf9403929}, {0xf94033e8, 0x52800013, 0x910163e0, 0x52800101, 0x94004df9, 0xf85c83a8, 0x9030da49, 0xf9403929}, "TCC: audit-token preflight answers granted without tccd", 0, 0, 0},
    /* corecrypto's AccelerateCrypto_SHA256_compress uses the SHA256 instructions, each one a trap here (code signing hashes
       every page it checks). It now jumps to AccelerateCrypto_SHA256_compress_arm64neon, the same work in plain NEON. */
    {0x880, 5, {0xd503245f, 0xb0000123, 0xb5000041, 0xd65f03c0, 0x9137c063}, {0xd503245f, 0x14009aff, 0xb5000041, 0xd65f03c0, 0x9137c063}, "corecrypto: SHA256 in NEON instead of the SHA instructions", 0, 0, 0},
    /* AppKit's -[NSApplication _initializeSafeAperture] asks LaunchServices whether the app wants the notch compatibility
       mode. At first boot lsd is busy building its database for many minutes, and loginwindow waits there before its
       first window. There is no notch: it returns at once. */
    /* Its prologue is common: the adrp and add after it are what make it this function. */
    {0xa4c, 8, {0xd503237f, 0xa9bd57f6, 0xa9014ff4, 0xa9027bfd, 0x910083fd, 0xaa0003f3, 0xd034ced5, 0x910be2a0}, {0xd65f03c0, 0xa9bd57f6, 0xa9014ff4, 0xa9027bfd, 0x910083fd, 0xaa0003f3, 0xd034ced5, 0x910be2a0}, "AppKit: no notch compatibility check", 0, 0, 0},
    /* loginwindow logs in the auto-login user only on its first run after boot: when /var/run/com.apple.loginwindow.
       didRunThisBoot is not there yet. When WindowServer restarts, a new loginwindow finds it and shows the login form.
       It now always counts as the first run. */
    {0xe5c, 5, {0x91085800, 0x910143e1, 0x94033b6d, 0x34000180, 0x52802008}, {0x91085800, 0x910143e1, 0x94033b6d, 0xd503201f, 0x52802008}, "loginwindow: auto-login on every run", 0, 0, 0},
    /* SkyLight's WSCAWindowBacking::PopulateFlattenedContent flattens a window with the Metal compositor, which the
       software compositor does not have (WSGetCompositorMetal() is NULL): WindowServer crashed when the user session
       started. A window is never flattened now, which is how the software compositor draws it anyway. */
    {0xef8, 8, {0xaa1703e0, 0xd2800001, 0x97fb8671, 0x34000c60, 0xf941ce60, 0xb4000080, 0xf9419261, 0x940596fe}, {0xaa1703e0, 0xd2800001, 0x97fb8671, 0x14000063, 0xf941ce60, 0xb4000080, 0xf9419261, 0x940596fe}, "WindowServer: windows are not flattened without Metal", 0, 0, 0},
    /* The other way into it: a window already being flattened, whose representation is not an IOSurface, goes to the
       Metal compositor too. It is unflattened instead (the same call as above, reason 1). */
    {0x048, 8, {0xaa0003f8, 0xf941a668, 0x39490108, 0xf9401800, 0x7100051f, 0x54001481, 0xf9403800, 0xf9019a60}, {0xaa0003f8, 0xf941a668, 0x39490108, 0xf9401800, 0x7100051f, 0x540001a1, 0xf9403800, 0xf9019a60}, "WindowServer: no Metal flattening", 0, 0, 0},
};
static int user_patches(volatile u32 *p, u32 pc, u64 *x0) {
    int done = 0;
    for (u32 i = 0; i < sizeof upatch / sizeof *upatch; i++) {
        volatile u32 *q = p + upatch[i].at / 4; u32 j = 0;
        while (j < upatch[i].n && q[j] == upatch[i].from[j]) j++;
        if (j < upatch[i].n) continue;
        for (j = 0; j < upatch[i].n; j++) q[j] = upatch[i].to[j];
        if (upatch[i].ret && pc == upatch[i].ret && *x0 == upatch[i].x0) *x0 = upatch[i].new_x0;
        if (upatch[i].what) { puts_("[mon] "); puts_(upatch[i].what); puts_("\n"); }
        done++;
    }
    return done;
}
static int rewrite_page(u64 pc, Frame *f) {
    u32 fsc; u64 pa = guest_va(pc & ~0xfffULL, 0, 0, &fsc); if (!pa) return 0;
    volatile u32 *p = (volatile u32 *)pa;
    for (int i = 0; i < 1024; i++) { u32 r = one_to_one(p[i]); if (r) p[i] = r; }
    user_patches(p, pc & 0xfff, &f->x[0]);
    for (u64 a = pa; a < pa + 4096; a += 64) __asm__ volatile("dc cvau, %0" ::"r"(a));
    __asm__ volatile("dsb ish\nic ialluis\ndsb ish\nisb"); return 1;
}

/* A page whose code only traps for crypto is never rewritten: its patches are put in when it traps, the first time. */
static int patch_page(u64 pc, Frame *f) {
    u32 fsc; u64 pa = guest_va(pc & ~0xfffULL, 0, 0, &fsc); if (!pa) return 0;
    if (!user_patches((volatile u32 *)pa, pc & 0xfff, &f->x[0])) return 0;
    for (u64 a = pa; a < pa + 4096; a += 64) __asm__ volatile("dc cvau, %0" ::"r"(a));
    __asm__ volatile("dsb ish\nic ialluis\ndsb ish\nisb"); return 1;
}

/* ---- AES, SHA, SHA3, PMULL, dot product ---- */
static u8 sbox[256], inv[256]; static volatile int ready;
static u8 xt(u8 a) { return a << 1 ^ (a >> 7) * 0x1b; }
static void aes_init(void) {
    u8 p = 1, q = 1;
    do { p = p ^ xt(p); q ^= q << 1; q ^= q << 2; q ^= q << 4; if (q & 0x80) q ^= 9;
         u8 x = q ^ (u8)(q << 1 | q >> 7) ^ (u8)(q << 2 | q >> 6) ^ (u8)(q << 3 | q >> 5) ^ (u8)(q << 4 | q >> 4); sbox[p] = x ^ 0x63; inv[x ^ 0x63] = p; } while (p != 1);
    sbox[0] = 0x63; inv[0x63] = 0; __asm__ volatile("dmb ish"); ready = 1;
}
static u8 mul(u8 a, u8 b) { u8 r = 0; for (; b; b >>= 1, a = xt(a)) if (b & 1) r ^= a; return r; }
int crypto(u32 w) {
    u32 rd = w & 31, rn = w >> 5 & 31, rm = w >> 16 & 31, ra = w >> 10 & 31; Q d, n, m, a, r;
    qget(rd, &d); qget(rn, &n); qget(rm, &m);
    if ((w & 0xffff0c00) == 0x4e280800) {
        u32 op = w >> 12 & 31; if (op < 4 || op > 7) return 0;
        if (!ready) aes_init();
        if (op < 6) { for (int i = 0; i < 16; i++) d.b[i] ^= n.b[i];
            for (int i = 0; i < 16; i++) r.b[i] = op == 4 ? sbox[d.b[(i + 4 * (i & 3)) & 15]] : inv[d.b[(i - 4 * (i & 3)) & 15]]; }
        else for (int c = 0; c < 16; c += 4) for (int i = 0; i < 4; i++) {
            u8 *s = &n.b[c]; static const u8 e[4] = {2, 3, 1, 1}, dd[4] = {14, 11, 13, 9}; u8 v = 0;
            for (int j = 0; j < 4; j++) v ^= mul(s[(i + j) & 3], op == 6 ? e[j] : dd[j]);
            r.b[c + i] = v; }
        qput(rd, &r); return 1;
    }
    if ((w & 0xffe08c00) == 0x5e000000) { /* SHA1C/P/M/SU0, SHA256H/H2/SU1 */
        u32 op = w >> 12 & 7;
        if (op < 3) { u32 y = n.s[0], *x = d.s;
            for (int e = 0; e < 4; e++) { u32 t = op == 0 ? ((x[2] ^ x[3]) & x[1]) ^ x[3] : op == 1 ? x[1] ^ x[2] ^ x[3] : (x[1] & x[2]) | (x[1] & x[3]) | (x[2] & x[3]);
                y += ror32(x[0], 27) + t + m.s[e]; x[1] = ror32(x[1], 2); u32 o = x[3]; x[3] = x[2]; x[2] = x[1]; x[1] = x[0]; x[0] = y; y = o; } }
        else if (op == 3) { r.d[0] = d.d[1] ^ d.d[0] ^ m.d[0]; r.d[1] = n.d[0] ^ d.d[1] ^ m.d[1]; d = r; }
        else if (op < 6) { Q x = op == 4 ? d : n, y = op == 4 ? n : d;
            for (int e = 0; e < 4; e++) { u32 *X_ = x.s, *Y = y.s; u32 ch = ((Y[1] ^ Y[2]) & Y[0]) ^ Y[2], mj = (X_[0] & X_[1]) | ((X_[0] | X_[1]) & X_[2]);
                u32 t = Y[3] + (ror32(Y[0], 6) ^ ror32(Y[0], 11) ^ ror32(Y[0], 25)) + ch + m.s[e]; u32 nx = t + X_[3]; u32 ny = t + (ror32(X_[0], 2) ^ ror32(X_[0], 13) ^ ror32(X_[0], 22)) + mj;
                X_[3] = X_[2]; X_[2] = X_[1]; X_[1] = X_[0]; X_[0] = ny; Y[3] = Y[2]; Y[2] = Y[1]; Y[1] = Y[0]; Y[0] = nx; }
            d = op == 4 ? x : y; }
        else if (op == 6) { u32 T[4] = {n.s[1], n.s[2], n.s[3], m.s[0]}, v[4] = {m.s[2], m.s[3], 0, 0};
            for (int e = 0; e < 4; e++) { if (e > 1) v[e] = r.s[e - 2]; r.s[e] = (ror32(v[e], 17) ^ ror32(v[e], 19) ^ v[e] >> 10) + d.s[e] + T[e]; } d = r; }
        else return 0;
        qput(rd, &d); return 1;
    }
    if ((w & 0xffff0c00) == 0x5e280800) {
        u32 op = w >> 12 & 31;
        if (op == 0) { r.d[0] = ror32(n.s[0], 2); r.d[1] = 0; }
        else if (op == 1) { u32 t[4] = {d.s[0] ^ n.s[1], d.s[1] ^ n.s[2], d.s[2] ^ n.s[3], d.s[3]}; for (int i = 0; i < 4; i++) r.s[i] = ror32(t[i], 31); r.s[3] ^= ror32(t[0], 30); }
        else if (op == 2) { u32 t[4] = {d.s[1], d.s[2], d.s[3], n.s[0]}; for (int i = 0; i < 4; i++) r.s[i] = (ror32(t[i], 7) ^ ror32(t[i], 18) ^ t[i] >> 3) + d.s[i]; }
        else return 0;
        qput(rd, &r); return 1;
    }
    if ((w & 0xbfe0fc00) == 0x0ee0e000) { int h = w >> 30 & 1; u64 x = n.d[h], y = m.d[h]; r.d[0] = r.d[1] = 0;
        for (int i = 0; i < 64; i++) if (y >> i & 1) { r.d[0] ^= x << i; if (i) r.d[1] ^= x >> (64 - i); } qput(rd, &r); return 1; }
    if ((w & 0xffe0fc00) == 0xce608000) { /* SHA512H */
#define R3(v, a, b, c) (ror64(v, a) ^ ror64(v, b) ^ ror64(v, c))
        u64 y1 = m.d[1], hi = ((y1 & n.d[0]) ^ (~y1 & n.d[1])) + R3(y1, 14, 18, 41) + d.d[1], t = hi + m.d[0];
        r.d[1] = hi; r.d[0] = ((t & y1) ^ (~t & n.d[0])) + R3(t, 14, 18, 41) + d.d[0]; qput(rd, &r); return 1; }
    if ((w & 0xffe0fc00) == 0xce608400) { /* SHA512H2 */
        u64 y0 = m.d[0], y1 = m.d[1], x = n.d[0], hi = ((x & y1) ^ (x & y0) ^ (y1 & y0)) + R3(y0, 28, 34, 39) + d.d[1];
        r.d[1] = hi; r.d[0] = ((hi & y0) ^ (hi & y1) ^ (y1 & y0)) + R3(hi, 28, 34, 39) + d.d[0]; qput(rd, &r); return 1; }
    if ((w & 0xffe0fc00) == 0xce608800) { /* SHA512SU1 */
        for (int i = 0; i < 2; i++) r.d[i] = d.d[i] + (ror64(n.d[i], 19) ^ ror64(n.d[i], 61) ^ n.d[i] >> 6) + m.d[i]; qput(rd, &r); return 1; }
    if ((w & 0xfffffc00) == 0xcec08000) { /* SHA512SU0 */
        u64 a1 = d.d[1], x = n.d[0]; r.d[0] = d.d[0] + (ror64(a1, 1) ^ ror64(a1, 8) ^ a1 >> 7); r.d[1] = a1 + (ror64(x, 1) ^ ror64(x, 8) ^ x >> 7); qput(rd, &r); return 1; }
    if ((w & 0xff808000) == 0xce000000) { /* EOR3, BCAX, SM3SS1(no) */
        u32 op = w >> 21 & 3; qget(ra, &a); if (op > 1) return 0;
        for (int i = 0; i < 2; i++) r.d[i] = op == 0 ? n.d[i] ^ m.d[i] ^ a.d[i] : n.d[i] ^ (m.d[i] & ~a.d[i]); qput(rd, &r); return 1; }
    if ((w & 0xffe0fc00) == 0xce608c00) { for (int i = 0; i < 2; i++) r.d[i] = n.d[i] ^ rol64(m.d[i], 1); qput(rd, &r); return 1; }
    if ((w & 0xffe00000) == 0xce800000) { u32 s = w >> 10 & 63; for (int i = 0; i < 2; i++) { u64 t = n.d[i] ^ m.d[i]; r.d[i] = s ? ror64(t, s) : t; } qput(rd, &r); return 1; }
    if ((w & 0x9f20fc00) == 0x0e009400) { int q = w >> 30 & 1, u = w >> 29 & 1; if ((w >> 22 & 3) != 2) return 0; /* SDOT/UDOT */
        for (int i = 0; i < (q ? 4 : 2); i++) { u32 s = d.s[i]; for (int j = 0; j < 4; j++) s += u ? (u32)n.b[4 * i + j] * m.b[4 * i + j] : (u32)((int)(signed char)n.b[4 * i + j] * (signed char)m.b[4 * i + j]); d.s[i] = s; }
        if (!q) d.d[1] = 0; qput(rd, &d); return 1; }
    return 0;
}

/* ---- half precision (FEAT_FP16), which the A72 does not have: only the moves, which is what Apple's code uses it for ---- */
static int fp16(Frame *f, u32 w) {
    u32 rd = w & 31, rn = w >> 5 & 31; Q q = {{0, 0}};
    if ((w & 0xffe01fe0) == 0x1ee01000) {                    /* FMOV Hd, #imm */
        u32 i = w >> 13 & 0xff, b6 = i >> 6 & 1;
        q.h[0] = (i >> 7) << 15 | (!b6) << 14 | (b6 ? 3 : 0) << 12 | (i >> 4 & 3) << 10 | (i & 15) << 6; qput(rd, &q); return 1; }
    if ((w & 0x7ffffc00) == 0x1ee70000) { q.h[0] = X(f, rn); qput(rd, &q); return 1; }          /* FMOV Hd, Wn/Xn */
    if ((w & 0x7ffffc00) == 0x1ee60000) { qget(rn, &q); setX(f, rd, q.h[0]); return 1; }      /* FMOV Wd/Xd, Hn */
    return 0;
}

/* ---- system registers ---- */
static int sysreg(Frame *f, u32 w, int el0) {
    int rd = w >> 21 & 1; u32 rt = w & 31, k = w >> 5 & 0x7fff, op0 = w >> 19 & 3, op1 = w >> 16 & 7, n = w >> 12 & 15, m = w >> 8 & 15, op2 = w >> 5 & 7; u64 v = rd ? 0 : X(f, rt);
    if (el0) return 0;
    if (op0 == 1 && n == 8) { mmu_tlbi(op1, m, op2, v); return 1; }
    if (op0 == 1 && n == 7 && m == 8) { WR(par_el1, mmu_at(v, op2)); return 1; }
    if (op0 != 3) return 0;
    if (op1 == 0 && (n == 12 || (n == 4 && m == 6)) && gic_sysreg(k, rd, &v)) { if (rd) setX(f, rt, v); return 1; }
    switch (k) {
    case SR(3, 0, 1, 0, 0): if (rd) v = mmu_sysreg_read(R_SCTLR); else mmu_sysreg_write(R_SCTLR, v); break;
    case SR(3, 0, 1, 0, 1): break;                                                       /* ACTLR */
    case SR(3, 0, 1, 0, 2): v = RD(cpacr_el1); break;
    case SR(3, 0, 2, 0, 0): if (rd) v = mmu_sysreg_read(R_TTBR0); else mmu_sysreg_write(R_TTBR0, v); break;
    case SR(3, 0, 2, 0, 1): if (rd) v = mmu_sysreg_read(R_TTBR1); else mmu_sysreg_write(R_TTBR1, v); break;
    case SR(3, 0, 2, 0, 2): if (rd) v = mmu_sysreg_read(R_TCR); else mmu_sysreg_write(R_TCR, v); break;
    case SR(3, 0, 5, 1, 0): WR(afsr0_el1, v); break;
    case SR(3, 0, 5, 1, 1): WR(afsr1_el1, v); break;
    case SR(3, 0, 5, 2, 0): WR(esr_el1, v); break;
    case SR(3, 0, 6, 0, 0): WR(far_el1, v); break;
    case SR(3, 0, 10, 2, 0): WR(mair_el1, v); break;
    case SR(3, 0, 10, 3, 0): WR(amair_el1, v); break;
    case SR(3, 0, 13, 0, 1): WR(contextidr_el1, v); break;
    case SR(3, 0, 0, 4, 0): v = RD(id_aa64pfr0_el1) | 1 << 24; break;
    case SR(3, 0, 0, 5, 0): v = RD(id_aa64dfr0_el1); break;
    case SR(3, 0, 0, 6, 0): v = RD(id_aa64isar0_el1) & ~0xfff0ULL; break;                 /* no AES/SHA on BCM2711 */
    case SR(3, 0, 0, 7, 0): v = (RD(id_aa64mmfr0_el1) & ~0xf00000ULL) | 1 << 20; break;   /* 16 KiB, through the shadow */
    default:
        if (op1 == 0 && n == 0) { v = 0; break; }                                         /* other ID registers */
        if (n == 11 || n == 15) { v = 0; break; }                                         /* Apple IMPDEF: absent */
        return 0;
    }
    if (rd) setX(f, rt, v);
    return 1;
}

u64 emul_count[4];   /* user atomics, user crypto, kernel atomics, kernel crypto */
int emulate(Frame *f, u32 w, int el0, u64 pc, u64 spsr) {
    int r = 0; u32 top = w >> 24;
    if (el0 && one_to_one(w) && rewrite_page(pc, f)) return 1; /* run the rewritten page */
    if (top == 0xd5) r = sysreg(f, w, el0);
    else if ((w & 0x3b000000) == 0x38000000 || (w & 0x3f000000) == 0x08000000 || (w & 0x3f000000) == 0x19000000) { r = atomics(f, w, el0, pc, spsr); emul_count[el0 ? 0 : 2]++; if (r == 1 && el0) tramp_patch(pc, w); }
    else if ((top & 0x7f) == 0x1e && (w >> 22 & 3) == 3) r = fp16(f, w);
    else if (top == 0x4e || top == 0x5e || top == 0xce || top == 0x0e || top == 0x2e || top == 0x6e) { if (el0 && (top == 0x5e || top == 0xce)) patch_page(pc, f); r = crypto(w); emul_count[el0 ? 1 : 3]++; }
    if (r == 1 && el0) WR(elr_el1, pc + 4);
    return r;
}
