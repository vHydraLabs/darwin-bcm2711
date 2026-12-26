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
/* LDRAA/LDRAB -> LDR with the same offset, when it fits (else 0: emulated each time). Only for the instruction that
   trapped, never a whole page: a page of code can also hold constants, and 1 in 2048 random words looks like LDRAA. */
static u32 ldraa_to_ldr(u32 w) {
    if ((w & 0xff200400) != 0xf8200400) return 0;
    s32 off = (s32)(sext((w >> 22 & 1) << 9 | (w >> 12 & 0x1ff), 10) << 3); u32 rnt = w & 0x3ff;
    if (w >> 11 & 1) return off >= -256 && off < 256 ? 0xf8400c00 | ((u32)off & 0x1ff) << 12 | rnt : 0;   /* pre-index */
    if (off >= 0) return 0xf9400000 | (u32)(off >> 3) << 10 | rnt;                                      /* unsigned offset */
    return off >= -256 ? 0xf8400000 | ((u32)off & 0x1ff) << 12 | rnt : 0;                              /* LDUR */
}
static int patch_word(u64 pc, u32 from, u32 to) {
    u32 fsc; u64 pa = guest_va(pc, 0, 0, &fsc); if (!pa) return 0;
    volatile u32 *p = (volatile u32 *)pa; if (*p != from) return 0;
    *p = to; __asm__ volatile("dc cvau, %0\ndsb ish\nic ivau, %0\ndsb ish\nisb" ::"r"(pa)); __asm__ volatile("ic ialluis\ndsb ish\nisb"); return 1;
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
    /* corecrypto picks its AES code by returning a mode table: the ARM one uses the AES instructions, which the A72 of
       the Pi 4 does not have, so each one trapped (some 800 thousand while booting). These return the plain C
       implementations that corecrypto also carries (LibTomCrypt for ECB, Gladman for CBC). CTR, CFB and OFB are built
       on ECB. The CBC decryption entry starts inside the CBC encryption one's 8 words, so it must stay after it. */
    {0xd20, 8, {0x903795a0, 0x910e6000, 0xd65f03c0, 0x52800b08, 0x90000010, 0x9138e210, 0xdac123f0, 0xa9004008}, {0x903795a0, 0x910da000, 0xd65f03c0, 0x52800b08, 0x90000010, 0x9138e210, 0xdac123f0, 0xa9004008}, "corecrypto: AES ECB encryption: LibTomCrypt", 0, 0, 0},
    {0xe24, 8, {0x90379560, 0x911fe000, 0xd65f03c0, 0x90379560, 0x91208000, 0xd65f03c0, 0xd503237f, 0xd10103ff}, {0x90379560, 0x910f2000, 0xd65f03c0, 0x90379560, 0x91208000, 0xd65f03c0, 0xd503237f, 0xd10103ff}, "corecrypto: AES CBC encryption: Gladman", 0, 0, 0},
    {0xe30, 8, {0x90379560, 0x91208000, 0xd65f03c0, 0xd503237f, 0xd10103ff, 0xa90157f6, 0xa9024ff4, 0xa9037bfd}, {0x90379560, 0x91114000, 0xd65f03c0, 0xd503237f, 0xd10103ff, 0xa90157f6, 0xa9024ff4, 0xa9037bfd}, "corecrypto: AES CBC decryption: Gladman", 0, 0, 0},
    {0x4dc, 8, {0xb0379540, 0x9115c000, 0xd65f03c0, 0xb0379540, 0x9111c000, 0xd65f03c0, 0xa9402029, 0xd37ff908}, {0xb0379540, 0x911ce000, 0xd65f03c0, 0xb0379540, 0x9111c000, 0xd65f03c0, 0xa9402029, 0xd37ff908}, "corecrypto: AES ECB decryption: LibTomCrypt", 0, 0, 0},
    /* The rest of corecrypto's hardware AES (CTR, GCM, the random number generator) goes through these two functions,
       which the monitor would otherwise stop at for every AES instruction. Their first word becomes a mark that the
       monitor runs as the whole function (fn_aes below): one stop per call. */
    {0xb40, 8, {0xd503245f, 0xb940f004, 0x71001021, 0x3ce46805, 0x5400036b, 0x3dc00004, 0xd2800205, 0x4cdf2840},
               {0x0000a5e1, 0xb940f004, 0x71001021, 0x3ce46805, 0x5400036b, 0x3dc00004, 0xd2800205, 0x4cdf2840}, "corecrypto: AccelerateCrypto_ecb_AES_encrypt in the monitor", 0, 0, 0},
    {0xdd0, 8, {0xd503245f, 0x52801c03, 0x3dc00000, 0x90000002, 0x91328042, 0x3dc00406, 0xb900f023, 0x6f00e402},
               {0x0000a5e2, 0x52801c03, 0x3dc00000, 0x90000002, 0x91328042, 0x3dc00406, 0xb900f023, 0x6f00e402}, "corecrypto: ccaes_arm_encrypt_key256 in the monitor", 0, 0, 0},
    {0xd40, 8, {0xd503245f, 0x90000123, 0xb5000041, 0xd65f03c0, 0x91130063, 0x4cdf2840, 0x4cdf2875, 0x3cc10410},
               {0x0000a5e3, 0x90000123, 0xb5000041, 0xd65f03c0, 0x91130063, 0x4cdf2840, 0x4cdf2875, 0x3cc10410}, "corecrypto: AccelerateCrypto_SHA1_compress in the monitor", 0, 0, 0},
    {0x370, 8, {0xd503245f, 0x90000007, 0x910d00e7, 0x4c4068f0, 0x6e3f1fff, 0x3dc0007e, 0xb940f086, 0x4e1203de},
               {0x0000a5e4, 0x90000007, 0x910d00e7, 0x4c4068f0, 0x6e3f1fff, 0x3dc0007e, 0xb940f086, 0x4e1203de}, "corecrypto: aes_ctr_crypt in the monitor", 0, 0, 0},
    {0x3f0, 8, {0xd503245f, 0xb5000042, 0xd65f03c0, 0xb940f005, 0x710280bf, 0x540000e0, 0x710300bf, 0x540000a0},
               {0x0000a5e5, 0xb5000042, 0xd65f03c0, 0xb940f005, 0x710280bf, 0x540000e0, 0x710300bf, 0x540000a0}, "corecrypto: ccaes_arm_encrypt_cbc in the monitor", 0, 0, 0},
    /* libz's crc32 folds 16-byte blocks with PMULL, which the A72 does not have: it stopped here about 8 times for every
       64 bytes, millions of times a minute while lsd checked and saved its database (a third of all the time spent in the
       monitor). Its vector part becomes a mark that the monitor runs with the A72's own CRC32 instructions (fn_crc32). */
    {0x820, 8, {0xb0000023, 0x6e201c00, 0x4cdf7821, 0x91210063, 0x4e041c00, 0x4c402870, 0x6e211c00, 0x71004042},
               {0x0000a5e6, 0x6e201c00, 0x4cdf7821, 0x91210063, 0x4e041c00, 0x4c402870, 0x6e211c00, 0x71004042}, "libz: crc32 in the monitor", 0, 0, 0},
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

/* The corecrypto ECB getters sit on pages that never trap, so their patches above would never go in. An AES trap at
   one of these places in libcorecrypto tells where the shared cache is (its slide is the same in every process), and
   the getters' pages are patched from there. Unslid addresses of macOS 15.6.1 (24G90). */
static const struct { u64 pc; u32 w[4]; } cc_anchor[] = {
    {0x180206e04, {0x4e284841, 0x4e050021, 0x6e211c00, 0x5e010461}},   /* ccaes_arm_encrypt_key256 */
    {0x180206e48, {0x4e284847, 0x4e0500e7, 0x6e271cc6, 0x6e066047}},
    {0x1801d4824, {0x4e284887, 0x4e2868e7, 0x4e2848a7, 0x4e2868e7}},   /* Decrypt_Main_Loop_End */
};
static const u64 cc_getter[] = {0x1801d3d20, 0x1801df4dc};           /* ccaes_ecb_encrypt_mode, ccaes_ecb_decrypt_mode */
static int patch_page(u64 pc, Frame *f);
static void cc_getters(u64 pc, Frame *f) {
    static u64 slide = ~0ULL; static u32 tick;
    if (slide == ~0ULL) {
        for (u32 i = 0; i < sizeof cc_anchor / sizeof *cc_anchor; i++) {
            u64 d = pc - cc_anchor[i].pc; if (d & 0x3fff) continue;
            u32 fsc; u64 pa = guest_va(pc, 0, 0, &fsc); if (!pa || (pa & 0xfff) > 0xff0) continue;
            volatile u32 *q = (volatile u32 *)pa; u32 j = 0; while (j < 4 && q[j] == cc_anchor[i].w[j]) j++;
            if (j == 4) { slide = d; LOG("[mon] shared cache found"); logkv("slide", d); LOG("\n"); break; }
        }
        if (slide == ~0ULL) return;
    }
    if (tick++ & 1023) return;                                        /* now and then: a getter page may be mapped later */
    for (u32 i = 0; i < sizeof cc_getter / sizeof *cc_getter; i++) patch_page(cc_getter[i] + slide, f);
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
/* ---- half precision (FEAT_FP16): Apple's code uses it everywhere, the A72 has only the conversions ----
   Each half is widened to single precision, the A72 does the operation there, and the result is rounded back to half.
   Single precision has more than twice the bits of half plus two, so +, -, *, / and the square root come out exactly as
   the half instruction would give them. v29-v31 are borrowed and given back; FPCR is the guest's own. */
static u32 h2s(u32 h) { u32 r; __asm__ volatile("fmov s30, %w1\n fcvt s30, h30\n fmov %w0, s30" : "=r"(r) : "r"(h) : "v30"); return r; }
static u32 s2h(u32 x) { u32 r; __asm__ volatile("fmov s30, %w1\n fcvt h30, s30\n fmov %w0, s30" : "=r"(r) : "r"(x) : "v30"); return r & 0xffff; }
#define S2(ins) __asm__ volatile("fmov s30, %w1\n fmov s31, %w2\n " ins " s30, s30, s31\n fmov %w0, s30" : "=r"(r) : "r"(a), "r"(b) : "v30", "v31")
#define S1(ins) __asm__ volatile("fmov s30, %w1\n " ins " s30, s30\n fmov %w0, s30" : "=r"(r) : "r"(a) : "v30")
/* op: 0 mul 1 div 2 add 3 sub 4 max 5 min 6 maxnm 7 minnm 8 nmul 9 mulx 10 abd 11 recps 12 rsqrts */
static u32 h_op2(u32 op, u32 ha, u32 hb) {
    u32 a = h2s(ha), b = h2s(hb), r = 0;
    switch (op) {
    case 0: S2("fmul"); break; case 1: S2("fdiv"); break; case 2: S2("fadd"); break; case 3: S2("fsub"); break;
    case 4: S2("fmax"); break; case 5: S2("fmin"); break; case 6: S2("fmaxnm"); break; case 7: S2("fminnm"); break;
    case 8: S2("fnmul"); break; case 9: S2("fmulx"); break; case 10: S2("fabd"); break; case 11: S2("frecps"); break;
    case 12: S2("frsqrts"); break;
    }
    return s2h(r);
}
/* op: 0 mov 1 abs 2 neg 3 sqrt 8 frintn 9 frintp 10 frintm 11 frintz 12 frinta 14 frintx 15 frinti 16 recpe 17 rsqrte */
static int h_op1(u32 op, u32 ha, u32 *out) {
    u32 a = h2s(ha), r = 0;
    switch (op) {
    case 0: *out = ha; return 1; case 1: *out = ha & 0x7fff; return 1; case 2: *out = ha ^ 0x8000; return 1;
    case 3: S1("fsqrt"); break; case 8: S1("frintn"); break; case 9: S1("frintp"); break; case 10: S1("frintm"); break;
    case 11: S1("frintz"); break; case 12: S1("frinta"); break; case 14: S1("frintx"); break; case 15: S1("frinti"); break;
    case 16: S1("frecpe"); break; case 17: S1("frsqrte"); break;
    default: return 0;
    }
    *out = s2h(r); return 1;
}
static u32 h_cmp(u32 ha, u32 hb, int e) {                   /* NZCV in bits 31:28 */
    u32 a = h2s(ha), b = h2s(hb); u64 n;
    if (e) __asm__ volatile("fmov s30, %w1\n fmov s31, %w2\n fcmpe s30, s31\n mrs %0, nzcv" : "=r"(n) : "r"(a), "r"(b) : "v30", "v31", "cc");
    else __asm__ volatile("fmov s30, %w1\n fmov s31, %w2\n fcmp s30, s31\n mrs %0, nzcv" : "=r"(n) : "r"(a), "r"(b) : "v30", "v31", "cc");
    return n;
}
static u32 h_fma(u32 ha, u32 hb, u32 hc, int neg_prod, int neg_add) {   /* c + a*b, signs as asked */
    u32 a = h2s(ha ^ (neg_prod ? 0x8000 : 0)), b = h2s(hb), c = h2s(hc ^ (neg_add ? 0x8000 : 0)), r;
    __asm__ volatile("fmov s29, %w1\n fmov s30, %w2\n fmov s31, %w3\n fmadd s30, s29, s30, s31\n fmov %w0, s30" : "=r"(r) : "r"(a), "r"(b), "r"(c) : "v29", "v30", "v31");
    return s2h(r);
}
/* half to integer, rounding r: 0 nearest even, 1 +inf, 2 -inf, 3 zero, 4 nearest away; u unsigned; x 64 bits */
static u64 h_toint(u32 h, int rm, int u, int x) {
    u32 a = h2s(h); u64 r = 0;
#define CV(i) __asm__ volatile("fmov s30, %w1\n " i : "=r"(r) : "r"(a) : "v30")
    switch (rm * 4 + u * 2 + x) {
    case 0: CV("fcvtns %w0, s30"); r &= 0xffffffff; break;  case 1: CV("fcvtns %x0, s30"); break;
    case 2: CV("fcvtnu %w0, s30"); r &= 0xffffffff; break;  case 3: CV("fcvtnu %x0, s30"); break;
    case 4: CV("fcvtps %w0, s30"); r &= 0xffffffff; break;  case 5: CV("fcvtps %x0, s30"); break;
    case 6: CV("fcvtpu %w0, s30"); r &= 0xffffffff; break;  case 7: CV("fcvtpu %x0, s30"); break;
    case 8: CV("fcvtms %w0, s30"); r &= 0xffffffff; break;  case 9: CV("fcvtms %x0, s30"); break;
    case 10: CV("fcvtmu %w0, s30"); r &= 0xffffffff; break; case 11: CV("fcvtmu %x0, s30"); break;
    case 12: CV("fcvtzs %w0, s30"); r &= 0xffffffff; break; case 13: CV("fcvtzs %x0, s30"); break;
    case 14: CV("fcvtzu %w0, s30"); r &= 0xffffffff; break; case 15: CV("fcvtzu %x0, s30"); break;
    case 16: CV("fcvtas %w0, s30"); r &= 0xffffffff; break; case 17: CV("fcvtas %x0, s30"); break;
    case 18: CV("fcvtau %w0, s30"); r &= 0xffffffff; break; case 19: CV("fcvtau %x0, s30"); break;
    }
#undef CV
    return r;
}
static u32 h_fromint(u64 v, int u, int x) {                 /* through double: exact for 32 bits, one rounding to half */
    u32 r;
    if (!x) v = u ? (u32)v : (u64)(s64)(s32)v;
    if (u) __asm__ volatile("fmov d30, %1\n ucvtf d30, d30\n fcvt h30, d30\n fmov %w0, s30" : "=r"(r) : "r"(v) : "v30");
    else __asm__ volatile("fmov d30, %1\n scvtf d30, d30\n fcvt h30, d30\n fmov %w0, s30" : "=r"(r) : "r"(v) : "v30");
    return r & 0xffff;
}
static int cond(u32 c, u32 nzcv) {
    u32 n = nzcv >> 31 & 1, z = nzcv >> 30 & 1, cc = nzcv >> 29 & 1, v = nzcv >> 28 & 1, r;
    switch (c >> 1) { case 0: r = z; break; case 1: r = cc; break; case 2: r = n; break; case 3: r = v; break;
    case 4: r = cc && !z; break; case 5: r = n == v; break; case 6: r = n == v && !z; break; default: r = 1; }
    return (c & 1) && c != 15 ? !r : r;
}
static void setnzcv(u32 n) { WR(spsr_el1, (RD(spsr_el1) & ~0xf0000000ULL) | (n & 0xf0000000)); }

static int fp16_scalar(Frame *f, u32 w) {
    u32 rd = w & 31, rn = w >> 5 & 31, rm = w >> 16 & 31; Q q = {{0, 0}}, n, m, a;
    if ((w & 0xffe01fe0) == 0x1ee01000) {                    /* FMOV Hd, #imm */
        u32 i = w >> 13 & 0xff, b6 = i >> 6 & 1;
        q.h[0] = (i >> 7) << 15 | (!b6) << 14 | (b6 ? 3 : 0) << 12 | (i >> 4 & 3) << 10 | (i & 15) << 6; qput(rd, &q); return 1; }
    if ((w & 0x7ffffc00) == 0x1ee70000) { q.h[0] = X(f, rn); qput(rd, &q); return 1; }          /* FMOV Hd, Wn/Xn */
    if ((w & 0x7ffffc00) == 0x1ee60000) { qget(rn, &q); setX(f, rd, q.h[0]); return 1; }      /* FMOV Wd/Xd, Hn */
    if ((w & 0xffe00c00) == 0x1ee00800 && (w >> 12 & 15) <= 8) {                             /* FMUL ... FNMUL */
        qget(rn, &n); qget(rm, &m); q.h[0] = h_op2(w >> 12 & 15, n.h[0], m.h[0]); qput(rd, &q); return 1; }
    if ((w & 0xffe07c00) == 0x1ee04000) {                                                     /* FMOV, FABS, FNEG, FSQRT, FRINT* */
        u32 o; qget(rn, &n); if (!h_op1(w >> 15 & 63, n.h[0], &o)) return 0; q.h[0] = o; qput(rd, &q); return 1; }
    if ((w & 0xffe0fc07) == 0x1ee02000) {                                                     /* FCMP, FCMPE, with #0 */
        qget(rn, &n); qget(rm, &m); setnzcv(h_cmp(n.h[0], w & 8 ? 0 : m.h[0], w >> 4 & 1)); return 1; }
    if ((w & 0xffe00c00) == 0x1ee00400) {                                                     /* FCCMP, FCCMPE */
        qget(rn, &n); qget(rm, &m); u32 c = w >> 12 & 15;
        setnzcv(cond(c, RD(spsr_el1)) ? h_cmp(n.h[0], m.h[0], w >> 4 & 1) : (w & 15) << 28); return 1; }
    if ((w & 0xffe00c00) == 0x1ee00c00) {                                                     /* FCSEL */
        qget(rn, &n); qget(rm, &m); q.h[0] = cond(w >> 12 & 15, RD(spsr_el1)) ? n.h[0] : m.h[0]; qput(rd, &q); return 1; }
    if ((w & 0xffc00000) == 0x1fc00000) {                                                     /* FMADD, FMSUB, FNMADD, FNMSUB */
        u32 ra = w >> 10 & 31, o1 = w >> 21 & 1, o0 = w >> 15 & 1; qget(rn, &n); qget(rm, &m); qget(ra, &a);
        q.h[0] = h_fma(n.h[0], m.h[0], a.h[0], o0 ^ o1, o1); qput(rd, &q); return 1; }
    if ((w & 0x7f20fc00) == 0x1e200000 && (w >> 22 & 3) == 3) {                               /* half <-> integer */
        u32 rmode = w >> 19 & 3, op = w >> 16 & 7, x = w >> 31;
        if (op <= 1 || op == 4 || op == 5) { qget(rn, &n); setX(f, rd, h_toint(n.h[0], op >= 4 ? 4 : (rmode == 0 ? 0 : rmode == 1 ? 1 : rmode == 2 ? 2 : 3), op & 1, x)); return 1; }
        if ((op == 2 || op == 3) && rmode == 0) { q.h[0] = h_fromint(X(f, rn), op & 1, x); qput(rd, &q); return 1; }
    }
    return 0;
}

static u32 sat16(u64 v, int u) {                            /* a 32-bit conversion result, saturated to a 16-bit lane */
    if (u) return (u32)v > 0xffff ? 0xffff : (u32)v;
    s32 x = (s32)v; return (u16)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
}
/* Advanced SIMD on halves: three registers the same, two registers misc. Lanes one by one through the scalar helpers. */
static int fp16_vector(u32 w) {
    u32 rd = w & 31, rn = w >> 5 & 31, rm = w >> 16 & 31, lanes = w >> 30 & 1 ? 8 : 4, U = w >> 29 & 1, A = w >> 23 & 1; Q d, n, m, r = {{0, 0}};
    if ((w & 0x9f60c400) == 0x0e400400) {                    /* three same */
        u32 op = w >> 11 & 7, k = U << 4 | A << 3 | op; qget(rd, &d); qget(rn, &n); qget(rm, &m);
        for (u32 i = 0; i < lanes; i++) {
            u32 x = n.h[i], y = m.h[i], v, c;
            /* pairwise forms take their pairs from n then m */
            u32 px = i < lanes / 2 ? n.h[2 * i] : m.h[2 * i - lanes], py = i < lanes / 2 ? n.h[2 * i + 1] : m.h[2 * i + 1 - lanes];
            switch (k) {
            case 0x00: v = h_op2(6, x, y); break;  case 0x01: v = h_fma(x, y, d.h[i], 0, 0); break;
            case 0x02: v = h_op2(2, x, y); break;  case 0x03: v = h_op2(9, x, y); break;
            case 0x04: c = h_cmp(x, y, 0); v = (c >> 30 & 1) ? 0xffff : 0; break;               /* FCMEQ */
            case 0x06: v = h_op2(4, x, y); break;  case 0x07: v = h_op2(11, x, y); break;
            case 0x08: v = h_op2(7, x, y); break;  case 0x09: v = h_fma(x, y, d.h[i], 1, 0); break;
            case 0x0a: v = h_op2(3, x, y); break;  case 0x0e: v = h_op2(5, x, y); break;  case 0x0f: v = h_op2(12, x, y); break;
            case 0x10: v = h_op2(6, px, py); break; case 0x12: v = h_op2(2, px, py); break;
            case 0x13: v = h_op2(0, x, y); break;
            case 0x14: c = h_cmp(x, y, 1); v = (c >> 29 & 1) && !(c >> 28 & 1) ? 0xffff : 0; break;  /* FCMGE: C set, V clear */
            case 0x15: c = h_cmp(x & 0x7fff, y & 0x7fff, 1); v = (c >> 29 & 1) && !(c >> 28 & 1) ? 0xffff : 0; break;       /* FACGE */
            case 0x16: v = h_op2(4, px, py); break; case 0x17: v = h_op2(1, x, y); break;
            case 0x18: v = h_op2(7, px, py); break; case 0x1a: v = h_op2(10, x, y); break;
            case 0x1c: c = h_cmp(x, y, 1); v = c >> 28 == 2 ? 0xffff : 0; break;                /* FCMGT: only C set */
            case 0x1d: c = h_cmp(x & 0x7fff, y & 0x7fff, 1); v = c >> 28 == 2 ? 0xffff : 0; break;
            case 0x1e: v = h_op2(5, px, py); break;
            default: return 0;
            }
            r.h[i] = v;
        }
        qput(rd, &r); return 1;
    }
    if ((w & 0x9f7e0c00) == 0x0e780800) {                    /* two registers misc */
        u32 op = w >> 12 & 31, k = U << 6 | A << 5 | op; qget(rn, &n);
        for (u32 i = 0; i < lanes; i++) {
            u32 x = n.h[i], v, c;
            switch (k) {
            case 0x18: h_op1(8, x, &v); break;  case 0x19: h_op1(10, x, &v); break;
            case 0x1a: v = sat16(h_toint(x, 0, 0, 0), 0); break; case 0x1b: v = sat16(h_toint(x, 2, 0, 0), 0); break; case 0x1c: v = sat16(h_toint(x, 4, 0, 0), 0); break;
            case 0x1d: v = h_fromint((u64)(long)(short)x, 0, 1); break;
            case 0x2c: c = h_cmp(x, 0, 1); v = c >> 28 == 2 ? 0xffff : 0; break;                /* FCMGT #0 */
            case 0x2d: c = h_cmp(x, 0, 0); v = (c >> 30 & 1) ? 0xffff : 0; break;               /* FCMEQ #0 */
            case 0x2e: c = h_cmp(x, 0, 1); v = (c >> 31 & 1) ? 0xffff : 0; break;               /* FCMLT #0 */
            case 0x2f: v = x & 0x7fff; break;
            case 0x38: h_op1(9, x, &v); break;  case 0x39: h_op1(11, x, &v); break;
            case 0x3a: v = sat16(h_toint(x, 1, 0, 0), 0); break; case 0x3b: v = sat16(h_toint(x, 3, 0, 0), 0); break;
            case 0x3d: h_op1(16, x, &v); break;
            case 0x58: h_op1(12, x, &v); break; case 0x59: h_op1(14, x, &v); break;
            case 0x5a: v = sat16(h_toint(x, 0, 1, 0), 1); break; case 0x5b: v = sat16(h_toint(x, 2, 1, 0), 1); break; case 0x5c: v = sat16(h_toint(x, 4, 1, 0), 1); break;
            case 0x5d: v = h_fromint(x, 1, 1); break;
            case 0x6c: c = h_cmp(x, 0, 1); v = (c >> 29 & 1) && !(c >> 28 & 1) ? 0xffff : 0; break; /* FCMGE #0 */
            case 0x6d: c = h_cmp(x, 0, 1); v = ((c >> 31 & 1) || (c >> 30 & 1)) && !(c >> 28 & 1) ? 0xffff : 0; break; /* FCMLE #0 */
            case 0x6f: v = x ^ 0x8000; break;
            case 0x79: h_op1(15, x, &v); break;
            case 0x7a: v = sat16(h_toint(x, 1, 1, 0), 1); break; case 0x7b: v = sat16(h_toint(x, 3, 1, 0), 1); break;
            case 0x7d: h_op1(17, x, &v); break; case 0x7f: h_op1(3, x, &v); break;
            default: return 0;
            }
            r.h[i] = v;
        }
        qput(rd, &r); return 1;
    }
    return 0;
}
static int fp16(Frame *f, u32 w, int vec) {
    Q s29, s30, s31; qget(29, &s29); qget(30, &s30); qget(31, &s31);
    int r = vec ? fp16_vector(w) : fp16_scalar(f, w);
    /* the result went to the guest register with qput; give back what the helpers borrowed unless it is the result */
    u32 rd = w & 31; if (rd != 29) qput(29, &s29); if (rd != 30) qput(30, &s30); if (rd != 31) qput(31, &s31);
    return r;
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

/* ---- whole corecrypto functions, for the marks put in by upatch[] ----
   Round keys are kept as ARMv8 AES keeps them: 16 bytes per round in the standard byte order, and at 0xf0 the offset
   of the last round key (16 x rounds). */
static int gmem(Frame *f, u64 va, u8 *buf, u32 n, int wr, u64 pc, u64 spsr) {        /* guest user memory, any alignment */
    while (n) {
        int ab = 0; u8 *p = ptr(f, va, wr, 1, pc, spsr, &ab); if (ab || !p) return 0;
        u32 k = 4096 - (va & 4095); if (k > n) k = n;
        for (u32 i = 0; i < k; i++) { if (wr) p[i] = buf[i]; else buf[i] = p[i]; }
        va += k; buf += k; n -= k;
    }
    return 1;
}
static void aes_round(u8 *st, const u8 *k, int mix) {      /* AESE (and AESMC) */
    u8 t[16];
    for (int i = 0; i < 16; i++) st[i] ^= k[i];
    for (int i = 0; i < 16; i++) t[i] = sbox[st[(i + 4 * (i & 3)) & 15]];
    if (!mix) { for (int i = 0; i < 16; i++) st[i] = t[i]; return; }
    for (int c = 0; c < 16; c += 4) {
        u8 a0 = t[c], a1 = t[c + 1], a2 = t[c + 2], a3 = t[c + 3], x = a0 ^ a1 ^ a2 ^ a3;
        st[c] = a0 ^ x ^ xt(a0 ^ a1); st[c + 1] = a1 ^ x ^ xt(a1 ^ a2); st[c + 2] = a2 ^ x ^ xt(a2 ^ a3); st[c + 3] = a3 ^ x ^ xt(a3 ^ a0);
    }
}
/* One block with an expanded key as corecrypto keeps it (rk: last + 16 bytes; last 160, 192 or 224). */
static void aes_block(u8 *st, const u8 *rk, u32 last) {
    for (u32 r = 0; r + 16 < last; r += 16) aes_round(st, rk + r, 1);
    aes_round(st, rk + last - 16, 0); for (int i = 0; i < 16; i++) st[i] ^= rk[last + i];
}
static int aes_key(Frame *f, u64 ctx, u8 *rk, u32 *last, int cbc, u64 pc, u64 spsr) {      /* 1, 0 if not a key, 2 if aborted */
    if (!gmem(f, ctx + 0xf0, (u8 *)last, 4, 0, pc, spsr)) return 2;
    if (*last != 160 && *last != 192 && *last != 224) { if (cbc) return 0; *last = *last <= 160 ? 160 : *last <= 192 ? 192 : 224; }   /* as the CTR code reads it */
    return gmem(f, ctx, rk, *last + 16, 0, pc, spsr) ? 1 : 2;
}
/* aes_ctr_crypt(in, out, bytes, ctr, key): CTR mode, a big-endian counter whose low 64 bits count; the counter is
 * written back. ccaes_arm_encrypt_cbc(key, iv, blocks, in, out) -> 0, the last block written back as the iv.
 * At most 1024 blocks at a time, then the call starts again with what is left. */
static int fn_aes_modes(Frame *f, u32 w, u64 pc, u64 spsr) {
    if (!ready) aes_init();
    if (!f->x[2] || (w == 0xa5e4 && f->x[2] < 16)) { WR(elr_el1, f->x[30]); return 1; }                 /* nothing to do */
    u8 rk[256], c[16]; u32 last; int k = aes_key(f, w == 0xa5e4 ? f->x[4] : f->x[0], rk, &last, w == 0xa5e5, pc, spsr);
    if (k == 2) return 2;
    if (!k) { f->x[0] = ~0ULL; WR(elr_el1, f->x[30]); return 1; }
    u64 in = w == 0xa5e4 ? f->x[0] : f->x[3], out = w == 0xa5e4 ? f->x[1] : f->x[4], civ = w == 0xa5e4 ? f->x[3] : f->x[1];
    u64 n = w == 0xa5e4 ? f->x[2] / 16 : f->x[2], m = n < 1024 ? n : 1024;
    if (!gmem(f, civ, c, 16, 0, pc, spsr)) return 2;
    for (u64 b = 0; b < m; b++, in += 16, out += 16) {
        u8 d[16]; if (!gmem(f, in, d, 16, 0, pc, spsr)) return 2;
        if (w == 0xa5e4) {
            u8 ks[16]; for (int i = 0; i < 16; i++) ks[i] = c[i];
            aes_block(ks, rk, last); for (int i = 0; i < 16; i++) d[i] ^= ks[i];
            for (int i = 15; i >= 8; i--) if (++c[i]) break;                   /* the low 64 bits, no carry above */
        } else { for (int i = 0; i < 16; i++) d[i] ^= c[i]; aes_block(d, rk, last); for (int i = 0; i < 16; i++) c[i] = d[i]; }
        if (!gmem(f, out, d, 16, 1, pc, spsr)) return 2;
    }
    if (!gmem(f, civ, c, 16, 1, pc, spsr)) return 2;
    if (m < n) { if (w == 0xa5e4) { f->x[0] = in; f->x[1] = out; f->x[2] -= m * 16; } else { f->x[3] = in; f->x[4] = out; f->x[2] -= m; } return 1; }
    if (w == 0xa5e5) f->x[0] = 0;
    WR(elr_el1, f->x[30]); return 1;
}
static int fn_jumped;
/* AccelerateCrypto_SHA1_compress(state[5], nblocks, data): the SHA1 instructions, ~80 traps a block, are not on the A72.
 * At most 1024 blocks at a time: then the call runs again from its start with what is left, so EL2 never holds on long. */
static u32 rol(u32 v, u32 n) { return v << n | v >> (32 - n); }
static int fn_sha1(Frame *f, u64 pc, u64 spsr) {
    u32 h[5]; u64 n = f->x[1], p = f->x[2], k = n < 1024 ? n : 1024;
    if (!gmem(f, f->x[0], (u8 *)h, 20, 0, pc, spsr)) return 2;
    for (u64 b = 0; b < k; b++, p += 64) {
        u8 m[64]; u32 W[80]; if (!gmem(f, p, m, 64, 0, pc, spsr)) return 2;
        for (int i = 0; i < 16; i++) W[i] = (u32)m[4 * i] << 24 | (u32)m[4 * i + 1] << 16 | (u32)m[4 * i + 2] << 8 | m[4 * i + 3];
        for (int i = 16; i < 80; i++) W[i] = rol(W[i - 3] ^ W[i - 8] ^ W[i - 14] ^ W[i - 16], 1);
        u32 a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            u32 fn = i < 20 ? (bb & c) | (~bb & d) : i < 40 ? bb ^ c ^ d : i < 60 ? (bb & c) | (bb & d) | (c & d) : bb ^ c ^ d;
            u32 kk = i < 20 ? 0x5a827999 : i < 40 ? 0x6ed9eba1 : i < 60 ? 0x8f1bbcdc : 0xca62c1d6;
            u32 t = rol(a, 5) + fn + e + kk + W[i]; e = d; d = c; c = rol(bb, 30); bb = a; a = t;
        }
        h[0] += a; h[1] += bb; h[2] += c; h[3] += d; h[4] += e;
    }
    if (!gmem(f, f->x[0], (u8 *)h, 20, 1, pc, spsr)) return 2;
    if (k < n) { f->x[1] = n - k; f->x[2] = p; return 1; }          /* elr stays at the call: the rest next time */
    WR(elr_el1, f->x[30]); return 1;
}
/* libz's vector crc32(w0 = CRC so far, not inverted; x1 = data; w2 = length) folds max(16, w2 & ~15) bytes and returns
   the CRC in w0: the same as the CRC32X instruction over those bytes (checked against a simulation of Apple's code). */
static int fn_crc32(Frame *f, u64 pc, u64 spsr) {
    u32 c = (u32)f->x[0]; s32 len = (s32)f->x[2]; u64 va = f->x[1], n = len <= 16 ? 16 : (u64)len & ~15ULL, k = n < 0x40000 ? n : 0x40000;
    for (u64 d = 0; d < k;) {
        int ab = 0; const u8 *p = ptr(f, va + d, 0, 1, pc, spsr, &ab); if (ab || !p) return 2;
        u64 m = 4096 - ((va + d) & 4095); if (m > k - d) m = k - d;
        u64 i = 0;
        for (; i < m && ((u64)(p + i) & 7); i++) __asm__("crc32b %w0, %w0, %w1" : "+r"(c) : "r"((u32)p[i]));
        for (; i + 8 <= m; i += 8) __asm__("crc32x %w0, %w0, %1" : "+r"(c) : "r"(*(const u64 *)(p + i)));
        for (; i < m; i++) __asm__("crc32b %w0, %w0, %w1" : "+r"(c) : "r"((u32)p[i]));
        d += m;
    }
    f->x[0] = c;
    if (k < n) { f->x[1] = va + k; f->x[2] = (u32)(len - (s32)k); return 1; }    /* elr stays at the call: the rest next time */
    WR(elr_el1, f->x[30]); return 1;
}
static int fn_aes(Frame *f, u32 w, u64 pc, u64 spsr) {
    if (!ready) aes_init();
    if (w == 0xa5e1) {                                     /* AccelerateCrypto_ecb_AES_encrypt(ctx, nblocks, in, out) -> 0 */
        u8 rk[256]; u32 last; u64 in = f->x[2], out = f->x[3]; u32 n = (u32)f->x[1];
        if (!gmem(f, f->x[0] + 0xf0, (u8 *)&last, 4, 0, pc, spsr)) return 2;
        if (last < 160 || last > 224 || last & 15) return 0;
        if (!gmem(f, f->x[0], rk, last + 16, 0, pc, spsr)) return 2;
        for (u32 b = 0; b < n; b++, in += 16, out += 16) {
            u8 st[16]; if (!gmem(f, in, st, 16, 0, pc, spsr)) return 2;
            for (u32 r = 0; r + 16 < last; r += 16) aes_round(st, rk + r, 1);
            aes_round(st, rk + last - 16, 0); for (int i = 0; i < 16; i++) st[i] ^= rk[last + i];
            if (!gmem(f, out, st, 16, 1, pc, spsr)) return 2;
        }
        f->x[0] = 0;
    } else {                                               /* ccaes_arm_encrypt_key256(key, ctx) */
        u8 k[240]; static const u8 rcon[8] = {1, 2, 4, 8, 16, 32, 64, 128}; u32 last = 0xe0;
        if (!gmem(f, f->x[0], k, 32, 0, pc, spsr)) return 2;
        for (u32 i = 8; i < 60; i++) {
            u8 t[4]; for (int j = 0; j < 4; j++) t[j] = k[4 * (i - 1) + j];
            if (i % 8 == 0) { u8 a = t[0]; t[0] = sbox[t[1]] ^ rcon[i / 8 - 1]; t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[a]; }
            else if (i % 8 == 4) for (int j = 0; j < 4; j++) t[j] = sbox[t[j]];
            for (int j = 0; j < 4; j++) k[4 * i + j] = k[4 * (i - 8) + j] ^ t[j];
        }
        if (!gmem(f, f->x[1], k, 240, 1, pc, spsr) || !gmem(f, f->x[1] + 0xf0, (u8 *)&last, 4, 1, pc, spsr)) return 2;
    }
    WR(elr_el1, f->x[30]); fn_jumped = 1; return 1;         /* back to the caller */
}

u64 emul_count[4];   /* user atomics, user crypto, kernel atomics, kernel crypto */
/* Where the traps come from: the busiest instruction words, kept roughly (a small table, the smallest count is replaced). */
static struct { u64 pc; u32 w, n; } hot[32];
static void count_hot(u64 pc, u32 w) {
    u32 lo = 0;
    for (u32 i = 0; i < 32; i++) { if (hot[i].pc == pc) { hot[i].n++; return; } if (hot[i].n < hot[lo].n) lo = i; }
    hot[lo].pc = pc; hot[lo].w = w; hot[lo].n = 1;
}
void emul_hot_report(void) {
    for (u32 k = 0; k < 8; k++) {
        u32 b = 0; for (u32 i = 1; i < 32; i++) if (hot[i].n > hot[b].n) b = i;
        if (!hot[b].n) break;
        LOG("\n[mon] hot"); logkv("pc", hot[b].pc); logkv("insn", hot[b].w); logkv("n", hot[b].n); hot[b].n = 0; hot[b].pc = 0;
    }
}
int emulate(Frame *f, u32 w, int el0, u64 pc, u64 spsr) {
    int r = 0; u32 top = w >> 24;
    if (el0 && one_to_one(w) && rewrite_page(pc, f)) return 1; /* run the rewritten page */
    if (el0) { u32 l = ldraa_to_ldr(w); if (l && patch_word(pc, w, l)) return 1; }   /* elr stays at pc: it runs again as LDR */
    if (el0 && (w == 0xa5e4 || w == 0xa5e5)) { r = fn_aes_modes(f, w, pc, spsr); emul_count[1]++; return r; }
    if (el0 && w == 0xa5e3) { r = fn_sha1(f, pc, spsr); emul_count[1]++; return r; }
    if (el0 && w == 0xa5e6) { r = fn_crc32(f, pc, spsr); emul_count[1]++; return r; }
    if (el0 && (w == 0xa5e1 || w == 0xa5e2)) { fn_jumped = 0; r = fn_aes(f, w, pc, spsr); emul_count[1]++; return r; }
    if (top == 0xd5) r = sysreg(f, w, el0);
    else if ((w & 0x3b000000) == 0x38000000 || (w & 0x3f000000) == 0x08000000 || (w & 0x3f000000) == 0x19000000) { r = atomics(f, w, el0, pc, spsr); emul_count[el0 ? 0 : 2]++; if (el0) count_hot(pc, w); if (r == 1 && el0) tramp_patch(pc, w); }
    else if (((top & 0x7f) == 0x1e || (top & 0x7f) == 0x1f) && (w >> 22 & 3) == 3) r = fp16(f, w, 0);
    else if ((top & 0x9f) == 0x0e && ((w & 0x9f60c400) == 0x0e400400 || (w & 0x9f7e0c00) == 0x0e780800) && (r = fp16(f, w, 1))) ;
    else if (top == 0x4e || top == 0x5e || top == 0xce || top == 0x0e || top == 0x2e || top == 0x6e) { if (el0 && (top == 0x5e || top == 0xce || (w & 0xbf20fc00) == 0x0e20e000)) patch_page(pc, f); if (el0 && (w & 0xffff0c00) == 0x4e280800) { cc_getters(pc, f); static u32 t; if (!(t++ & 63)) patch_page(pc, f); } r = crypto(w); emul_count[el0 ? 1 : 3]++; if (el0) count_hot(pc, w); }
    if (r == 1 && el0) WR(elr_el1, pc + 4);
    return r;
}
