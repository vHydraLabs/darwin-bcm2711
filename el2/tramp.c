/* User atomics without a trap each time.
 *
 * The Cortex-A72 has no LSE atomics (CAS, SWP, LDADD...) nor LDAPUR/STLUR, and macOS's libraries use them everywhere:
 * emulating each one in EL2 cost tens of millions of traps per boot. The first time one traps here, the monitor writes
 * an ARMv8.0 version of it (lse.c) into a trampoline and replaces the instruction with a branch there.
 *
 * A branch reaches 128 MiB, and the trampoline must be mapped at the same address in every program that runs that code.
 * Only the dyld shared cache is handled: its code is shared by all programs, and it lies at one address in all of them.
 * Its trampolines go where the shared region has nothing: below the slid cache, and in the pages of the cache's range
 * that cachegaps.h lists (built for the cache of macOS 15.6.1, 24G90). The shadow page tables (mmu.c) map them in every
 * user address space that maps this cache. Another cache, or code outside the cache, keeps the trap.
 *
 * A trampoline uses the 128 bytes below the stack pointer (lse.c). The instruction is replaced only once it has trapped,
 * so it is known to be code. */
#include "mon.h"
#include "cachegaps.h"
#define NFREE (sizeof cache_free / sizeof *cache_free)
#define REACH 0x7f00000LL                                   /* what a branch reaches, less a page */
#define LONGEST 80                                          /* bytes: 20 words */
#define MAXP 1024
_Static_assert(CACHE_BASE == TRAMP_REGION, "the cache is not at the start of the shared region");

int lse_tramp(u32 w, u64 at, u64 back, u32 *o);

/* Addresses here are offsets from the slid cache: the same in every shared region that maps it. */
static u8 taken[NFREE];                                     /* a page of the list in use, or not free after all */
static s64 below = -4096;                                   /* the next page to use under the cache, going down */
/* The trampoline pages, by offset. Changed with the mmu lock held, which its readers hold too. */
static struct { s64 off; u32 pa, used; } tp[MAXP]; static u32 ntp;
static struct { u64 off, at; u32 w, tail; } site[16384];  /* each patched site and its trampoline, +1; tail: in cache_tail */
#define NTAIL (sizeof cache_tail / sizeof *cache_tail)
static u16 tail_used[NTAIL];                                /* bytes of each zero run given to trampolines */
static volatile u32 tlock; static u64 n_sites;
u64 tramp_stats[3];                                          /* sites patched, trampoline pages, sites that could not be */

static void take(void) { while (__atomic_exchange_n(&tlock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("yield"); }
static void give(void) { __atomic_store_n(&tlock, 0, __ATOMIC_RELEASE); }
static void sync_code(u64 pa, u64 len) {
    for (u64 a = pa & ~63ULL; a < pa + len; a += 64) __asm__ volatile("dc cvau, %0" ::"r"(a));
    __asm__ volatile("dsb ish\nic ialluis\ndsb ish\nisb");
}
static s64 dist(s64 a, s64 b) { return a > b ? a - b : b - a; }

/* For mmu.c: is this page the header of our cache? */
int tramp_cache_at(u64 pa) {
    const u8 *h = (const u8 *)pa; int same = *(const u64 *)h == 0x2031765f646c7964ULL;   /* "dyld_v1 " */
    for (int i = 0; i < 16; i++) same &= h[0x58 + i] == cache_uuid[i];
    return same;
}
/* For mmu.c, its lock held: the monitor page at offset `off` from the cache, or 0; and the offset of page i. */
u64 tramp_pa(s64 off) {
    u32 lo = 0, hi = ntp;
    if (off < below || off >= (s64)CACHE_SIZE) return 0;
    while (lo < hi) { u32 m = (lo + hi) / 2; if (tp[m].off < off) lo = m + 1; else hi = m; }
    return lo < ntp && tp[lo].off == off ? (u64)tp[lo].pa << 12 : 0;
}
int tramp_page(u32 i, s64 *off) { if (i >= ntp) return 0; *off = tp[i].off; return 1; }

/* A new trampoline page, if nothing of the program is there (or only the cache's own zeros). */
static int add_page(s64 off, u64 slide) {
    u32 fsc; u8 *g = (u8 *)guest_va(TRAMP_REGION + slide + off, 0, 1, &fsc);
    if (g) for (int k = 0; k < 4096; k++) if (g[k]) return -1;
    if (ntp == MAXP) return -1;
    u64 pa = mmu_alloc_page(); if (!pa) return -1;
    for (int k = 0; k < 1024; k++) ((u32 *)pa)[k] = 0;
    sync_code(pa, 4096);
    lock();
    u32 i = ntp; while (i && tp[i - 1].off > off) { tp[i] = tp[i - 1]; i--; }
    tp[i].off = off; tp[i].pa = pa >> 12; tp[i].used = 0; ntp++;
    unlock();
    mmu_forget_tramp(off);                                   /* a shadow entry may still show the cache's page there */
    return 0;
}

/* The trampoline page nearest to `u` with room for one more, made if need be: its index in tp, or -1. */
static int pick(s64 u, u64 slide) {
    int best = -1;
    for (u32 i = 0; i < ntp; i++)
        if (tp[i].used + LONGEST <= 4096 && dist(tp[i].off, u) <= REACH && (best < 0 || dist(tp[i].off, u) < dist(tp[best].off, u))) best = i;
    if (best >= 0) return best;
    if (ntp == MAXP) return -1;
    s64 off = 1;
    /* Under the cache, the shared region holds nothing: room without end, near its first images (for every slide seen). */
    while (off == 1 && -below <= (s64)mmu_min_slide() && dist(below, u) <= REACH) { if (!add_page(below, slide)) off = below; below -= 4096; }
    /* Else the nearest page of the list. */
    u32 lo = 0, hi = NFREE;
    while (lo < hi) { u32 m = (lo + hi) / 2; if ((s64)cache_free[m] << 12 < u) lo = m + 1; else hi = m; }
    for (u32 d = 0, out = 0; off == 1 && out != 3 && d < NFREE; d++)
        for (int side = 0; side < 2 && off == 1; side++) {
            s64 i = side ? (s64)lo + d : (s64)lo - 1 - d;
            if (i < 0 || i >= (s64)NFREE) { out |= 1 << side; continue; }
            s64 at = (s64)cache_free[i] << 12;
            if (dist(at, u) > REACH) { out |= 1 << side; continue; }
            if (taken[i]) continue;
            taken[i] = 1; if (!add_page(at, slide)) off = at;
        }
    for (u32 i = 0; off != 1 && i < ntp; i++) if (tp[i].off == off) return i;
    return -1;
}

/* No trampoline page in reach: a zero run of the cache's own code pages, the nearest with room (its offset, or 1). The
 * trampoline is then written into Apple's page in memory, like the other patches of user code. */
static s64 pick_tail(s64 u, u32 *k, const u8 *skip) {     /* skip: runs tried already (their page is not in memory) */
    s64 best = 1; u32 bi = 0;
    for (u32 i = 0; i < NTAIL; i++) {
        s64 at = (s64)(cache_tail[i] >> 8 << 6); u32 len = (u32)(cache_tail[i] & 255) << 6;
        if (skip[i] || tail_used[i] + (u32)LONGEST > len || dist(at, u) > REACH) continue;
        at += tail_used[i];
        if (best == 1 || dist(at, u) < dist(best, u)) { best = at; bi = i; }
    }
    *k = bi; return best;
}
static int write_tail(u64 slide, s64 at, u32 w, u64 back) {                /* words written, 0 if the page is not there */
    u32 fsc, buf[24]; u64 va = TRAMP_REGION + slide + at;
    u32 n = lse_tramp(w, va, back, buf); if (!n) return 0;
    u32 *g = (u32 *)guest_va(va, 0, 1, &fsc), *g2 = (u32 *)guest_va(va + 4 * n - 4, 0, 1, &fsc);
    if (!g || !g2 || (u64)g2 - (u64)g != 4 * n - 4) return 0;
    for (u32 i = 0; i < n; i++) g[i] = buf[i];
    sync_code((u64)g, 4 * n); return n;
}
/* A zero word ran at `pc`: the page that held a trampoline came back from disk without it. Write it again (1) or 0. */
/* Trampolines in the zero tails of Apple's __TEXT pages: off. Those pages are the files' own: when macOS drops one and
 * reads it again the trampoline is gone, and in tests on a fresh disk lsd's database and WindowServer's objects came out
 * corrupted with them on. Without them, an atomic with no room near it is emulated each time (slower, but right). */
#ifndef TAILS
#define TAILS 0
#endif
int tramp_refill(u64 pc) {
    s64 slide = mmu_cache_slide(); if (slide < 0) return 0;
    s64 u = (s64)(pc - TRAMP_REGION - slide); int ok = 0;
    take();
    for (u32 h = 0; h < sizeof site / sizeof *site; h++)
        if (site[h].off && site[h].tail && u >= (s64)site[h].at && u < (s64)site[h].at + LONGEST) { ok = write_tail(slide, site[h].at, site[h].w, TRAMP_REGION + slide + site[h].off - 1 + 4) > 0; break; }
    give(); return ok;
}
/* A user atomic at `pc` was just emulated: from now on it runs in its trampoline. */
void tramp_patch(u64 pc, u32 w) {
    s64 slide = mmu_cache_slide(); if (slide < 0) return;
    u64 u = pc - TRAMP_REGION - slide; if (u >= CACHE_SIZE) return;
    u32 fsc, buf[24], *code = (u32 *)guest_va(pc, 0, 1, &fsc); if (!code || *code != w) return;
    if (!lse_tramp(w, 0, 4, buf)) return;
    take();
    u32 h = (u32)((u >> 2) * 0x9e3779b97f4a7c15ULL >> 50) & (sizeof site / sizeof *site - 1), k = 0;
    for (; k < 64; k++, h = (h + 1) & (sizeof site / sizeof *site - 1)) if (!site[h].off || (site[h].off == u + 1 && site[h].w == w)) break;
    s64 at;
    if (k < 64 && site[h].off) { at = site[h].at; if (site[h].tail && !write_tail(slide, at, w, pc + 4)) { give(); return; } }   /* back from disk, or another slide */
    else {
        int i = k < 64 ? pick(u, slide) : -1;
        if (i < 0 && k < 64 && TAILS) {
            static u8 tried[NTAIL]; u32 ti = 0, n = 0; for (u32 j = 0; j < NTAIL; j++) tried[j] = 0;
            for (int t = 0; t < 32 && !n; t++) { at = pick_tail((s64)u, &ti, tried); if (at == 1) break; tried[ti] = 1; n = write_tail(slide, at, w, pc + 4); }
            if (!n) { tramp_stats[2]++; give(); return; }
            tail_used[ti] += 4 * n; site[h].off = u + 1; site[h].w = w; site[h].at = at; site[h].tail = 1; n_sites++;
            goto branch;
        }
        if (i < 0) { tramp_stats[2]++; give(); return; }
        at = tp[i].off + tp[i].used; u64 tpa = ((u64)tp[i].pa << 12) + tp[i].used;
        u32 n = lse_tramp(w, TRAMP_REGION + slide + at, pc + 4, (u32 *)tpa); sync_code(tpa, 4 * n);
        tp[i].used += 4 * n; site[h].off = u + 1; site[h].w = w; site[h].at = at; site[h].tail = 0; n_sites++;
    }
branch:
    *(volatile u32 *)code = 0x14000000 | ((u32)((at - (s64)u) >> 2) & 0x3ffffff); sync_code((u64)code, 4);
    tramp_stats[0] = n_sites; tramp_stats[1] = ntp;
    give();
}
