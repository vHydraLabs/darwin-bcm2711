/* Shadow stage-1 translation: XNU keeps its 16 KiB tables, the Cortex-A72 walks 4 KiB copies.
 *
 * The shadow tables are a software TLB. An entry only appears after a valid guest descriptor was read
 * and disappears on the guest's TLBI, which is exactly what the architecture allows a TLB to do.
 *
 * A miss must not reach EL1: XNU's vectors touch memory before they save ELR/SPSR/ESR/FAR, and a nested
 * EL1 abort would destroy those. So a missing entry is a *valid* shadow descriptor pointing at an
 * output address stage 2 does not map. The access then faults to EL2 and leaves EL1's registers alone. */
#include "mon.h"
#define POISON_PA 0x800000000ULL /* 32 GiB, never mapped at stage 2 */
#define PAGE 4096ULL
#define NSPACES 128
#define VA47 0x7fffffffffffULL
#define OA48 0xfffffffff000ULL
#define D_AF (1ULL << 10)
#define D_NG (1ULL << 11)

#define NOT_YET (-1LL)      /* Space.slide: no shared cache found yet; NOT_OURS: another cache (DriverKit's) */
#define NOT_OURS (-2LL)
typedef struct { u64 ttbr, root; u32 tg16, used, priv, scans; u64 stamp; s64 slide; } Space;   /* slide: of the shared cache it maps (tramp.c) */
static Space spaces[NSPACES], kspace, bspace;   /* bspace: the kernel tables a starting core uses before it joins the others */
#define KERNEL(s) ((s) == &kspace || (s) == &bspace)
static u64 g_ttbr1, stamp, pool_next = SHADOW_PA, free_list, tables_used;
static u64 poison[2][4]; /* [user][level 1..3 table] */
static struct { u64 sctlr, ttbr0, tcr, ttbr1; Space *sp, *k; } cpus[4];

static u64 *P(u64 pa) { return (u64 *)pa; }
static u64 leaf_poison(int user) { return POISON_PA | 3 | D_AF | 3 << 8 | (user ? 1 << 6 | D_NG : 0); }

static u64 raw_page(void) {
    if (free_list) { u64 p = free_list; free_list = P(p)[0]; return p; }
    if (pool_next >= SHADOW_PA + SHADOW_SIZE) return 0;
    u64 p = pool_next; pool_next += PAGE; return p;
}
static void fill(u64 t, u64 v) { for (int i = 0; i < 512; i++) P(t)[i] = v; }
static u64 poison_entry(int user, int level) { return level == 3 ? leaf_poison(user) : poison[user][level + 1] | 3; }

static void tlbi_all(void) { __asm__ volatile("dsb ish\ntlbi vmalle1is\ndsb ish\nisb"); }

/* Shadow level-3 tables of the shared region, shared by every program: XNU nests the same guest tables into all of
 * them, so a page of the dyld cache that one program faulted in is there for the next one too. A guest TLBI that
 * clears an entry clears it for all of them, which is only more misses. Freed only by flush_everything(). */
#define NSH 8192
#define SHB 16384                                        /* hash of sh[] by guest table and slice */
static struct { u64 gl3, tattr, table; u32 slice; } sh[NSH]; static u32 nsh; static u16 shhash[SHB];
static u32 shkey(u64 g, u32 slice) { return (u32)((g >> 14 ^ slice * 0x9e37) * 0x9e3779b1u >> 18) & (SHB - 1); }
static u64 shbits[SHADOW_SIZE / PAGE / 64];
static int is_shared(u64 t) { u64 i = (t - SHADOW_PA) / PAGE; return t >= SHADOW_PA && t < SHADOW_PA + SHADOW_SIZE && shbits[i / 64] >> (i % 64) & 1; }
static void free_tree(u64 t, int level, int user) {
    if (is_shared(t)) return;
    if (level < 3)
        for (int i = 0; i < 512; i++) {
            u64 e = P(t)[i];
            if ((e & 3) == 3 && e != poison_entry(user, level)) free_tree(e & OA48, level + 1, user);
        }
    P(t)[0] = free_list; free_list = t; tables_used--;
}
static void drop_space(Space *s) { /* caller invalidates the TLB before the pages are reused */
    int user = !s->priv;
    for (int i = 0; i < 512; i++) {
        u64 e = P(s->root)[i];
        P(s->root)[i] = poison_entry(user, 0);
        if (e != poison_entry(user, 0)) { DSB(); __asm__ volatile("tlbi vmalle1is\ndsb ish"); free_tree(e & OA48, 1, user); }
    }
}
static void flush_everything(void) {
    drop_space(&kspace); drop_space(&bspace);
    for (int i = 0; i < NSPACES; i++) if (spaces[i].used) drop_space(&spaces[i]);
    tlbi_all();
    for (u32 i = 0; i < nsh; i++) { u64 t = sh[i].table, k = (t - SHADOW_PA) / PAGE; shbits[k / 64] &= ~(1ULL << (k % 64)); P(t)[0] = free_list; free_list = t; tables_used--; }
    nsh = 0; for (u32 i = 0; i < SHB; i++) shhash[i] = 0;
}
static u64 new_table(int user, int level) {
    u64 t = raw_page();
    if (!t) return 0;
    tables_used++; fill(t, poison_entry(user, level)); return t;
}

static int in_use(Space *s) { for (int i = 0; i < 4; i++) if (cpus[i].sp == s) return 1; return 0; }

static Space *get_space(u64 ttbr, int tg16, int priv) {
    Space *victim = 0;
    for (int i = 0; i < NSPACES; i++) {
        Space *s = &spaces[i];
        if (s->used && s->ttbr == ttbr && s->tg16 == (u32)tg16 && s->priv == (u32)priv) { s->stamp = ++stamp; return s; }
        if (in_use(s)) continue;
        if (!victim || (!s->used && victim->used) || (s->used == victim->used && s->stamp < victim->stamp)) victim = s;
    }
    if (victim->used) { drop_space(victim); tlbi_all(); }
    if (!victim->root) victim->root = raw_page();
    fill(victim->root, poison_entry(!priv, 0));
    victim->ttbr = ttbr; victim->tg16 = tg16; victim->priv = priv; victim->used = 1; victim->slide = NOT_YET; victim->scans = 0; victim->stamp = ++stamp;
    DSB();
    return victim;
}

/* ---- guest table walk ---- */
typedef struct { u64 desc, pa, size, tattr; u32 level, fault; } Walk;

static int guest_ram(u64 pa) { return pa >= GUEST_PA && pa < GUEST_PA + GUEST_SIZE; }

static void walk(u64 ttbr, int tg16, u64 va, Walk *w) {
    u32 bits = tg16 ? 11 : 9, shift = tg16 ? 14 : 12; u64 t = ttbr & 0xfffffffffffeULL & ~((1ULL << shift) - 1);
    w->tattr = 0; w->fault = 0;
    for (u32 l = tg16 ? 1 : 0; l < 4; l++) {
        u32 sh = shift + bits * (3 - l); u64 idx = (va & VA47) >> sh & ((1ULL << bits) - 1);
        w->level = l;
        if (!guest_ram(t)) { w->fault = 4 | l; return; }
        u64 d = *(volatile u64 *)(t + idx * 8);
        if (!(d & 1) || (l == 3 && !(d & 2))) { w->fault = 4 | l; return; }
        if (l == 3 || !(d & 2)) {
            w->desc = d; w->size = 1ULL << sh; w->pa = d & OA48 & ~(w->size - 1);
            if (!(d & D_AF)) w->fault = 8 | l;
            return;
        }
        w->tattr |= d; t = d & OA48 & ~((1ULL << shift) - 1);
    }
}

/* Stage-1 leaf attributes for the shadow, table attributes merged in. */
static u64 leaf_bits(const Walk *w) {
    u64 a = w->desc & (0xffcULL | 3ULL << 53);
    if (w->tattr & 1ULL << 62) a |= 1 << 7;          /* APTable[1]: read-only */
    if (w->tattr & 1ULL << 61) a &= ~(1ULL << 6);    /* APTable[0]: no EL0 */
    a |= (w->tattr >> 60 & 1) << 54 | (w->tattr >> 59 & 1) << 53;
    return a;
}

static int stub_va(u64 va, Walk *w) {
    if (va < STUB_VA || va >= STUB_VA + STUB_SIZE) return 0;
    w->fault = 0; w->tattr = 0; w->size = 0x4000; w->pa = STUB_PA + ((va - STUB_VA) & ~0x3fffULL);
    w->desc = w->pa | 3 | D_AF | 3 << 8 | 1 << 7 | 1ULL << 54; w->level = 3;
    if (va - STUB_VA >= GPU_RW_OFF) w->desc = (w->desc & ~(1ULL << 7)) | 1ULL << 53;   /* gpu/kext's data: writable, not code */
    return 1;
}

/* The guest's level-3 table (16 KiB granule) that maps va, and the table attributes above it; 0 if a block or a fault
 * comes first. install() reads its neighbours from there instead of walking the tables again for each of them. */
static volatile u64 *l3_table(u64 ttbr, u64 va, u64 *tattr) {
    u64 t = ttbr & 0xfffffffffffeULL & ~0x3fffULL; *tattr = 0;
    for (u32 l = 1; l < 3; l++) {
        if (!guest_ram(t)) return 0;
        u64 d = *(volatile u64 *)(t + ((va & VA47) >> (14 + 11 * (3 - l)) & 2047) * 8);
        if ((d & 3) != 3) return 0;
        *tattr |= d; t = d & OA48 & ~0x3fffULL;
    }
    return guest_ram(t) ? (volatile u64 *)t : 0;
}
static void lookup_guest(Space *s, u64 va, Walk *w) {
    if (KERNEL(s) && stub_va(va, w)) return;
    walk(s == &kspace ? g_ttbr1 : s->ttbr, s->tg16, va, w);
}
/* ---- the trampoline pages of tramp.c ----
 * They sit at fixed distances from the dyld shared cache, which a program may map at one of several slides: the same
 * pages of code, so the same branches, in each. A shared region is told by the table XNU nests into every program that
 * uses it, the one under the cache's header. */
#define TRAMP_DESC (3 | D_AF | 3 << 8 | 3 << 6 | 1ULL << 53 | D_NG)   /* EL0 may read and run it */
static struct { u64 table, slide; } regions[8]; static u32 nregions;
static u64 level2(Space *s, u64 va) {                    /* the guest's level-2 descriptor of va, 0 if none */
    u32 bits = s->tg16 ? 11 : 9, shift = s->tg16 ? 14 : 12; u64 t = s->ttbr & 0xfffffffffffeULL & ~((1ULL << shift) - 1);
    for (u32 l = s->tg16 ? 1 : 0; l <= 2; l++) {
        if (!guest_ram(t)) return 0;
        u64 d = *(volatile u64 *)(t + ((va & VA47) >> (shift + bits * (3 - l)) & ((1ULL << bits) - 1)) * 8);
        if ((d & 3) != 3) return 0;
        if (l == 2) return d;
        t = d & OA48 & ~((1ULL << shift) - 1);
    }
    return 0;
}
static u64 table_of(Space *s, u64 d) { return d & OA48 & ~((s->tg16 ? 0x4000ULL : 0x1000ULL) - 1); }
/* The first page of the shared region that is mapped and starts like a cache: its address, 0 for none. */
static u64 find_header(Space *s, u64 *pa) {
    u64 slot = s->tg16 ? 0x2000000 : 0x200000, step = s->tg16 ? 0x4000 : 0x1000;
    for (u64 a = TRAMP_REGION; a < TRAMP_REGION + 0x200000000ULL; a = (a & ~(slot - 1)) + slot) {
        u64 d = level2(s, a); if (!d || !guest_ram(table_of(s, d))) continue;
        volatile u64 *t = (volatile u64 *)table_of(s, d);
        for (u64 i = (a & (slot - 1)) / step; i < slot / step; i++) {
            u64 e = t[i], p = e & OA48 & ~(step - 1);
            if ((e & 3) == 3 && guest_ram(p) && *(volatile u64 *)p == 0x2031765f646c7964ULL) { *pa = p; return (a & ~(slot - 1)) + i * step; }   /* "dyld_v1 " */
        }
    }
    return 0;
}
static void forget_tramps(Space *s);
/* Which slide of our cache space `s` maps; the lock is held. */
static s64 space_slide(Space *s) {
    if (KERNEL(s) || s->priv) return NOT_OURS;
    if (s->slide != NOT_YET) return s->slide;
    for (u32 i = 0; i < nregions; i++) {
        u64 d = level2(s, TRAMP_REGION + regions[i].slide);
        if (d && table_of(s, d) == regions[i].table) { s->slide = regions[i].slide; forget_tramps(s); return s->slide; }
    }
    if (s->scans++ % 64) return NOT_YET;                  /* the header may be paged out: look again later */
    u64 pa, h = find_header(s, &pa); if (!h) return NOT_YET;
    if (!tramp_cache_at(pa)) { s->slide = NOT_OURS; static int n; if (!n++) { LOG("[mon] another shared cache"); logkv("at", h); LOG("\n"); } return NOT_OURS; }
    s->slide = h - TRAMP_REGION; forget_tramps(s);
    if (nregions < 8) { regions[nregions].table = table_of(s, level2(s, h)); regions[nregions].slide = s->slide; nregions++; LOG("[mon] shared cache"); logkv("slide", s->slide); LOG("\n"); }
    return s->slide;
}
static u64 tramp_at(Space *s, u64 va) {
    if (KERNEL(s) || s->priv || s->slide < 0) return 0;
    return tramp_pa((s64)(va & VA47 & ~(PAGE - 1)) - (s64)(TRAMP_REGION + s->slide));
}
/* For tramp.c: the slide of the cache the running program maps (negative: none of ours), the smallest slide seen. */
s64 mmu_cache_slide(void) { lock(); Space *s = cpus[cpuid()].sp; s64 r = s ? space_slide(s) : NOT_OURS; unlock(); return r; }
u64 mmu_min_slide(void) { u64 m = ~0ULL; for (u32 i = 0; i < nregions; i++) if (regions[i].slide < m) m = regions[i].slide; return m; }
static void lookup(Space *s, u64 va, Walk *w) {
    u64 t = tramp_at(s, va);
    if (t) { w->fault = 0; w->tattr = 0; w->size = PAGE; w->pa = t; w->desc = t | TRAMP_DESC; w->level = 3; return; }
    lookup_guest(s, va, w);
}
static Space *space_for(u64 va) { return va >> 55 & 1 ? (cpus[cpuid()].k ? cpus[cpuid()].k : &kspace) : cpus[cpuid()].sp; }

static u64 *shadow_slot(Space *s, u64 va, int leaf_level, int create) {
    int user = !s->priv; u64 t = s->root;
    for (int l = 0;; l++) {
        u64 *e = &P(t)[va >> (39 - 9 * l) & (l ? 511 : 255)];
        if (l == leaf_level) return e;
        u64 v = *e;
        if ((v & 3) == 1 || v == poison_entry(user, l)) {
            if (!create) return (v & 3) == 1 ? e : 0;
            u64 n = new_table(user, l + 1);
            if (!n) return 0;
            DSB(); *e = v = n | 3;
        }
        t = v & OA48;
    }
}

/* Apple's CPUs keep the instruction cache coherent, so XNU never cleans code it has just written. The A72 fetches from
 * L2, behind the data cache: do it for XNU whenever a page becomes executable. Returns 1 if anything was cleaned. */
static int clean_code(u64 e, u64 len) {
    u64 pa = e & OA48;
    if ((e >> 53 & 3) == 3 || !guest_ram(pa)) return 0;
    for (u64 a = pa; a < pa + len; a += 64) __asm__ volatile("dc cvau, %0" ::"r"(a));
    return 1;
}
static void drop_icache(void) { __asm__ volatile("dsb ish\nic ialluis\ndsb ish\nisb"); }
/* One page: clean it to the point of unification and invalidate only its own instruction cache lines, which leaves
 * every other core's cached code alone (ic ialluis makes all of them fetch everything again). */
static int clean_page(u64 e) {
    u64 pa = e & OA48;
    if ((e >> 53 & 3) == 3 || !guest_ram(pa)) return 0;
    for (u64 a = pa; a < pa + PAGE; a += 64) __asm__ volatile("dc cvau, %0" ::"r"(a));
    __asm__ volatile("dsb ish");
    for (u64 a = pa; a < pa + PAGE; a += 64) __asm__ volatile("ic ivau, %0" ::"r"(a));
    return 1;
}

static u16 shidx[SHADOW_SIZE / PAGE];                    /* shadow table -> 1 + its index in sh[] */
static void share_l3(Space *s, u64 va) {
    if (KERNEL(s) || s->priv || !s->tg16 || va < TRAMP_REGION || va >= TRAMP_REGION + 0x200000000ULL) return;
    u64 tat; volatile u64 *g = l3_table(s->ttbr, va, &tat);
    tat &= 15ULL << 59;
    u64 *e2 = shadow_slot(s, va, 2, g != 0); if (!e2) return;
    u32 slice = va >> 21 & 15;
    if ((*e2 & 3) == 3 && is_shared(*e2 & OA48)) {
        /* Still the guest table it was made from? XNU "unnests" a range a program writes to: from then on it has its
         * own table there, and must not see, or write into, the one all the others share. */
        u32 k = shidx[((*e2 & OA48) - SHADOW_PA) / PAGE] - 1;
        if (g && sh[k].gl3 == (u64)g && sh[k].tattr == tat && sh[k].slice == slice) return;
        *e2 = poison_entry(1, 2); tlbi_all();
    }
    if (!g || *e2 != poison_entry(1, 2)) return;
    u32 h = shkey((u64)g, slice);
    for (u32 p = 0; p < SHB && shhash[(h + p) & (SHB - 1)]; p++) { u32 i = shhash[(h + p) & (SHB - 1)] - 1; if (!(sh[i].gl3 == (u64)g && sh[i].slice == slice && sh[i].tattr == tat)) continue;
        /* Made for another program: anything in it that the guest table no longer says goes (the guest may have freed
         * that table and used the page again while no program we keep had it). */
        u64 *t = P(sh[i].table), base = va & ~0x1fffffULL; Walk n; n.size = 0x4000; n.tattr = tat; n.level = 3; int any = 0;
        for (u32 j = 0; j < 512; j++) {
            if (t[j] == poison_entry(1, 3)) continue;
            u64 o = (u64)j << 12, d = g[(base + o) >> 14 & 2047], v = 0, tp = tramp_at(s, base + o);
            if (tp) v = tp | TRAMP_DESC;
            else if ((d & 3) == 3 && d & D_AF) { n.desc = d; n.pa = d & OA48 & ~0x3fffULL; v = (n.pa + (o & 0x3fff)) | leaf_bits(&n) | 3; }
            if (t[j] != v) { t[j] = poison_entry(1, 3); any = 1; }
        }
        if (any) tlbi_all();
        DSB(); *e2 = sh[i].table | 3; return;
    }
    if (nsh == NSH) return;
    u64 t = new_table(1, 3); if (!t) return;
    { u32 p = h; while (shhash[p]) p = (p + 1) & (SHB - 1); shhash[p] = (u16)(nsh + 1); }
    u64 k = (t - SHADOW_PA) / PAGE; shbits[k / 64] |= 1ULL << (k % 64); shidx[k] = (u16)(nsh + 1);
    sh[nsh].gl3 = (u64)g; sh[nsh].tattr = tat; sh[nsh].table = t; sh[nsh].slice = slice; nsh++;
    DSB(); *e2 = t | 3;
}
static u64 pool_flushes;
u64 shared_tables(void) { return nsh; }
u64 pool_resets(void) { return pool_flushes; }
u64 pool_used(void) { return tables_used; }
static void install(Space *s, u64 va, Walk *w) {
    va &= VA47;
    for (int again = 0; again < 2; again++) {
        if (w->size >= 0x200000) {
            u64 *e = shadow_slot(s, va, 2, 1);
            if (e) {
                u64 old = *e, base = va & ~0x1fffffULL;
                u64 v = (w->pa + (base & (w->size - 1))) | leaf_bits(w) | 1;
                if (old != v && clean_code(v, 0x200000)) drop_icache();
                *e = v; DSB();
                if ((old & 3) == 3 && old != poison_entry(!s->priv, 2)) { tlbi_all(); free_tree(old & OA48, 3, !s->priv); }
                return;
            }
        } else if ((share_l3(s, va & VA47), shadow_slot(s, va, 3, 1))) {
            /* Copy every valid neighbour in this 2 MiB: a TLB may load entries ahead of use. */
            u64 *t = (u64 *)((u64)shadow_slot(s, va, 3, 0) & ~0xfffULL), base = va & ~0x1fffffULL, hi = KERNEL(s) ? ~VA47 : 0; int code = 0;
            /* New code pages are only installed next to the page that faulted: each costs a cache clean of its own. */
            u64 near = va & ~0x3fffULL, tat; volatile u64 *l3 = 0;
            if (s->tg16 && !(KERNEL(s) && (hi | base) + 0x200000 > STUB_VA && (hi | base) < STUB_VA + STUB_SIZE))
                l3 = l3_table(s == &kspace ? g_ttbr1 : s->ttbr, hi | base, &tat);
            for (u64 o = 0; o < 0x200000;) {
                Walk n;
                if (l3) {
                    u64 d = l3[((hi | base | o) & VA47) >> 14 & 2047];
                    n.fault = (d & 3) != 3 || !(d & D_AF); n.desc = d; n.size = 0x4000; n.pa = d & OA48 & ~0x3fffULL; n.tattr = tat; n.level = 3;
                } else lookup_guest(s, hi | base | o, &n);
                u64 step = s->tg16 ? 0x4000 : 0x1000;
                for (u64 k = 0; k < step; k += PAGE) {
                    u64 v, tp = tramp_at(s, base + o + k);
                    if (tp) v = tp | TRAMP_DESC;
                    else if (!n.fault && n.size <= 0x4000) v = (n.pa + ((o + k) & (n.size - 1))) | leaf_bits(&n) | 3;
                    else continue;
                    if (t[(o + k) >> 12] != v) {
                        if ((v >> 53 & 3) != 3 && ((base + o) & ~0x3fffULL) != near && !tp) { t[(o + k) >> 12] = poison_entry(!s->priv, 3); continue; }
                        if (clean_page(v)) code = 1; DSB(); t[(o + k) >> 12] = v;
                    }
                }
                o += step;
            }
            if (code) { if ((RD(ctr_el0) >> 14 & 3) == 3) __asm__ volatile("dsb ish\nisb"); else drop_icache(); }   /* PIPT: lines by address are enough */
            DSB(); return;
        }
        pool_flushes++; flush_everything(); /* pool exhausted: start over, as a TLB would */
    }
    LOG("[mon] shadow pool too small\n"); for (;;);
}

static void tlbi_va_local(u64 va) { u64 a = va >> 12 & 0xfffffffffffULL; __asm__ volatile("dsb ishst\ntlbi vaae1, %0\ndsb ish\nisb" ::"r"(a)); }

static int perm_ok(const Walk *w, int write, int exec, int el0) {
    u64 a = leaf_bits(w);
    if (el0 && !exec && !(a & 1 << 6)) return 0;
    if (write && a & 1 << 7) return 0;
    if (exec && a >> (el0 ? 54 : 53) & 1) return 0;
    return 1;
}

void inject_abort(Frame *f, u32 ec_low, u32 iss, u64 far, u64 pc, u64 spsr) {
    u32 m = spsr & 15, off = m == 0 ? 0x400 : m & 1 ? 0x200 : 0;
    WR(esr_el1, (u64)(ec_low + (m ? 1 : 0)) << 26 | 1u << 25 | iss);
    WR(far_el1, far); WR(elr_el1, pc); WR(spsr_el1, spsr);
    f->elr = RD(vbar_el1) + off; f->spsr = 0x3c5; ISB();
}

/* Stage-2 abort on a poisoned entry. */
u64 fault_kind[6], tlbi_kind[3];                 /* prof.c: kernel/user x data/code, then not found / big install */
int mmu_abort(Frame *f, u64 esr, u64 va) {
    u32 ec = esr >> 26 & 63, iss = esr & 0x1ffffff; Walk w;
    fault_kind[(va >> 55 & 1 ? 0 : 2) + (ec == 0x20)]++;
    lock();
    Space *s = space_for(va);
    if (s->slide == NOT_YET && va >= TRAMP_REGION && va < TRAMP_REGION + 0x200000000ULL) space_slide(s);
    lookup(s, va, &w);
    if (!w.fault) { install(s, va, &w); unlock(); tlbi_va_local(va); return 1; }
    unlock(); fault_kind[4]++;
    static int n;
    if (f->spsr & 15 && n++ < 12) { LOG("[mon] EL1 fault"); logkv("va", va); logkv("pc", f->elr); logkv("esr", esr); logkv("fsc", w.fault); logkv("ttbr0", cpus[cpuid()].ttbr0); logkv("ttbr1", g_ttbr1); logkv("tcr", cpus[cpuid()].tcr); LOG("\n"); }
    inject_abort(f, ec & ~1u, (iss & (1 << 6 | 1 << 8)) | w.fault, va, f->elr, f->spsr);
    return 1;
}

u64 guest_va(u64 va, int write, int el0, u32 *fsc) {
    Walk w;
    if (!(cpus[cpuid()].sctlr & 1)) return va;
    if (va >> 55 & 1) { if (el0) { *fsc = 4; return 0; } } else va &= 0xffffffffffffffULL;
    lock(); Space *s = space_for(va); lookup(s, va, &w); unlock();
    if (w.fault) { *fsc = w.fault; return 0; }
    if (!perm_ok(&w, write, 0, el0)) { *fsc = 12 | w.level; return 0; }
    return w.pa + (va & (w.size - 1));
}

/* AT S1E{1,0}{R,W}: result in PAR_EL1 format. */
u64 mmu_at(u64 va, u32 op2) {
    Walk w; lock(); Space *s = space_for(va); lookup(s, va, &w); unlock();
    if (!w.fault && !perm_ok(&w, op2 & 1, 0, op2 >> 1)) w.fault = 12 | w.level;
    if (w.fault) return 1 | (u64)w.fault << 1 | 1 << 11;
    u64 attr = RD(mair_el1) >> ((w.desc >> 2 & 7) * 8) & 0xff;
    return ((w.pa + (va & (w.size - 1))) & OA48) | attr << 56 | (w.desc >> 8 & 3) << 7 | 1 << 11;
}

/* ---- TLB maintenance ----
 * Only entries the shadow really held can be in a TLB, so only those are invalidated. A cached poison entry is
 * harmless: its fault leads to a fresh lookup. */
#define NDIRTY 64
static u64 dirty[NDIRTY]; static u32 ndirty;
static void mark(u64 va) { if (ndirty < NDIRTY) dirty[ndirty] = va; ndirty++; }
static void tlbi_dirty(void) {
    if (ndirty > NDIRTY) tlbi_all();
    else if (ndirty) {
        DSB();
        for (u32 i = 0; i < ndirty; i++) __asm__ volatile("tlbi vaae1is, %0" ::"r"(dirty[i] >> 12 & 0xfffffffffffULL));
        __asm__ volatile("dsb ish\nisb");
    }
    ndirty = 0;
}
static void clear_va(Space *s, u64 va, u64 len) {
    u64 hi = KERNEL(s) ? 0xffffULL << 48 | 1ULL << 47 : 0; va &= VA47; int user = !s->priv;
    for (u64 end = va + len; va < end;) {
        u64 *e = shadow_slot(s, va, 3, 0);
        if (e && (*e & 3) == 1) { *e = poison_entry(user, 2); mark(hi | va); }     /* 2 MiB block */
        else if (e) { if (*e != poison_entry(user, 3)) { *e = poison_entry(user, 3); mark(hi | va); } va += PAGE; continue; }
        va = (va & ~0x1fffffULL) + 0x200000;
    }
}
static void clear_spaces(u64 va, u64 len, int any_asid, u32 asid) {
    if (va >> 55 & 1) { if (len > 1ULL << 31) { drop_space(&kspace); drop_space(&bspace); } else { clear_va(&kspace, va, len); clear_va(&bspace, va, len); } return; }
    for (int i = 0; i < NSPACES; i++)
        if (spaces[i].used && (any_asid || spaces[i].ttbr >> 48 == asid)) {
            if (len > 1ULL << 31) drop_space(&spaces[i]); else clear_va(&spaces[i], va, len);
        }
}
void mmu_tlbi(u32 op1, u32 crm, u32 op2, u64 a) {
    (void)op1; u32 asid = a >> 48; int range = crm == 2 || crm == 5 || crm == 6;
    lock();
    tlbi_kind[range ? 0 : op2 == 0 || op2 == 2 ? 1 : 2]++;                   /* ranges, whole address spaces, single pages */
    if (range) {
        u32 tg = a >> 46 & 3, sh = tg == 1 ? 12 : tg == 2 ? 14 : 16;
        u64 len = ((a >> 39 & 31) + 1) << (5 * (a >> 44 & 3) + 1) << sh, va = (u64)((s64)(a << 27) >> 27) << sh;
        clear_spaces(va, len, op2 & 2, asid);
    } else if (op2 == 0) flush_everything();
    else if (op2 == 2) { for (int i = 0; i < NSPACES; i++) if (spaces[i].used && spaces[i].ttbr >> 48 == asid) drop_space(&spaces[i]); }
    else {
        u64 va = (u64)((s64)(a << 20) >> 8);
        clear_spaces(va & ~0x3fffULL, 0x4000, op2 & 2, asid);
    }
    tlbi_dirty(); unlock();
}

/* A new trampoline page: no shadow entry may still show what the guest has there, at any slide. */
void mmu_forget_tramp(s64 off) {
    lock();
    for (u32 i = 0; i < nregions; i++) clear_spaces((TRAMP_REGION + regions[i].slide + off) & ~0x3fffULL, 0x4000, 1, 0);
    tlbi_dirty(); unlock();
}
static void forget_tramps(Space *s) {
    s64 off;
    for (u32 i = 0; tramp_page(i, &off); i++) clear_va(s, TRAMP_REGION + s->slide + off, PAGE);
    tlbi_dirty();
}
u64 mmu_alloc_page(void) { lock(); u64 p = raw_page(); unlock(); return p; }   /* for good: never part of a table */
void mmu_refetch(u64 pa) { pa &= ~0xfffULL; for (u64 a = pa; a < pa + PAGE; a += 64) __asm__ volatile("dc cvau, %0" ::"r"(a)); drop_icache(); }
void mmu_forget(u64 va) { lock(); clear_spaces(va & ~0x3fffULL, 0x4000, 1, 0); tlbi_dirty(); unlock(); }

/* ---- translation control registers ---- */
#define SCTLR_RES1 0x30d00800ULL
#define SCTLR_OK (0x1005ULL | 1 << 1 | 3 << 3 | 1 << 14 | 1 << 15 | 1 << 16 | 1 << 18 | 1 << 26 | 1 << 9 | 1 << 19)
/* `boot`: the V=P tables in use while the MMU goes on. Only EL1 runs there, and EL1 cannot execute from
 * a user-writable page, so that space gets the EL1-only poison. */
static void load_ttbr0(u32 c, int boot) {
    int tg16 = (cpus[c].tcr >> 14 & 3) == 2, priv = boot || (cpus[c].sp && cpus[c].sp->priv && cpus[c].sp->ttbr == cpus[c].ttbr0);
    lock(); cpus[c].sp = 0; Space *s = get_space(cpus[c].ttbr0, tg16, priv); cpus[c].sp = s; unlock();
    WR(ttbr0_el1, s->root | (cpus[c].ttbr0 >> 48) << 48); ISB();
}
u64 mmu_sysreg_read(u32 r) {
    u32 c = cpuid();
    return r == R_SCTLR ? cpus[c].sctlr : r == R_TTBR0 ? cpus[c].ttbr0 : r == R_TTBR1 ? cpus[c].ttbr1 : cpus[c].tcr;
}
void mmu_sysreg_write(u32 r, u64 v) {
    u32 c = cpuid();
    if (r == R_SCTLR) {
        u64 was = cpus[c].sctlr; cpus[c].sctlr = v;
        if ((v ^ was) & 1) {
            u64 h = RD(hcr_el2); WR(hcr_el2, v & 1 ? h & ~(1ULL << 12) : h | 1ULL << 12); ISB();
            if (v & 1) load_ttbr0(c, 1);
            tlbi_all();
        }
        WR(sctlr_el1, (v & SCTLR_OK) | SCTLR_RES1);
    } else if (r == R_TTBR0) { cpus[c].ttbr0 = v; if (cpus[c].sctlr & 1) load_ttbr0(c, 0); }
    else if (r == R_TTBR1) {
        /* Core 0 owns the kernel's tables. A core that starts runs a while on the boot tables: give it a space of its own
           then, instead of throwing away everybody's. */
        lock(); cpus[c].ttbr1 = v;
        if (c == 0 || !g_ttbr1) { if (v != g_ttbr1) { g_ttbr1 = v; drop_space(&kspace); tlbi_all(); } cpus[c].k = &kspace; }
        else if (v == g_ttbr1) cpus[c].k = &kspace;
        else { if (bspace.ttbr != v) { bspace.ttbr = v; drop_space(&bspace); tlbi_all(); } cpus[c].k = &bspace; }
        Space *k = cpus[c].k; unlock();
        WR(ttbr1_el1, k->root); ISB(); __asm__ volatile("tlbi vmalle1\ndsb nsh\nisb");
    } else {
        u64 old = cpus[c].tcr; cpus[c].tcr = v;
        /* T0SZ=T1SZ=17, 4 KiB granules, 44-bit output; keep cacheability, shareability, TBI, A1, EPD */
        WR(tcr_el1, (v & 0x3f00) | 17 | 17 << 16 | (v & 0x3f000000) | 2ULL << 30 | 4ULL << 32 | (v & (3ULL << 37 | 1 << 22 | 1 << 7 | 1 << 23)));
        if ((old ^ v) >> 14 & 3 && cpus[c].sctlr & 1) load_ttbr0(c, 0);
    }
    ISB();
}

/* ---- stage 2 and EL2's own map ---- */
static u64 s2_l1[512] __attribute__((aligned(4096))), s2_low[512] __attribute__((aligned(4096))), s2_io[512] __attribute__((aligned(4096))), s2_uart[512] __attribute__((aligned(4096))), el2_low[512] __attribute__((aligned(4096)));
static u64 el2_l1[512] __attribute__((aligned(4096))), el2_io[512] __attribute__((aligned(4096)));
void el2_mmu_on(u64 ttbr, u64 tcr, u64 mair);
#define S2_NORMAL (0xfULL << 2 | 3 << 6 | 3 << 8 | D_AF | 1)
#define S2_UNCACHED (5ULL << 2 | 3 << 6 | 3 << 8 | D_AF | 1)
#define S2_DEVICE (1ULL << 2 | 3 << 6 | D_AF | 1)
void mmu_init_cpu(u32 c) {
    if (c == 0) {
        for (u64 i = 0; i < 512; i++) {
            u64 a = i << 21, io = 0xc0000000ULL + a, uart = 0xfe200000ULL + (i << 12);
            int screen = fb_base && a + 0x200000 > fb_base && a < fb_base + fb_size, gpu = a >= V3D_PT_PA && a < V3D_PT_PA + 0x600000;
            int fb = screen || a == USB_PA || gpu;                                                                   /* uncached */
            /* Map only RAM that exists and is ours: the CPU may read ahead anywhere it finds a mapping. Code: the first 2 MiB. */
            el2_low[i] = fb ? a | 2 << 2 | 1ULL << 54 | 3 << 8 | D_AF | 1 : a < BUNDLE_END ? a | (i ? 1ULL << 54 : 0) | 3 << 8 | D_AF | 1 : 0;
            s2_uart[i] = uart == 0xfe201000 ? 0 : uart | S2_DEVICE | 2;
            /* The page-table walker reads the shadow tables through stage 2; the guest may not write them. */
            s2_low[i] = a >= SHADOW_PA && a < MON_END ? a | (S2_NORMAL & ~(2ULL << 6)) : screen || gpu ? a | S2_UNCACHED : 0;   /* gpu: the V3D driver's page table and scratch page */
            s2_io[i] = io < 0xfc000000 ? 0 : io == VGIC_PA || io == 0xff800000 ? 0 : io | S2_DEVICE;
            el2_io[i] = io < 0xfc000000 ? 0 : io | 1 << 2 | 1ULL << 54 | 3 << 8 | D_AF | 1;
        }
        s2_io[(0xfe200000 - 0xc0000000) >> 21] = (u64)s2_uart | 3;
        _Static_assert(GUEST_PA == 0x40000000 && GUEST_PA + GUEST_SIZE <= 0xc0000000 && !(GUEST_SIZE & 0x3fffffff), "guest RAM: whole GiB up to 3 GiB");
        s2_l1[0] = (u64)s2_low | 3; s2_l1[3] = (u64)s2_io | 3;
        for (u64 g = GUEST_PA; g < GUEST_PA + GUEST_SIZE; g += 0x40000000) { s2_l1[g >> 30] = g | S2_NORMAL; el2_l1[g >> 30] = g | 1ULL << 54 | 3 << 8 | D_AF | 1; }
        el2_l1[24] = 0x600000000ULL | 1 << 2 | 1ULL << 54 | 3 << 8 | D_AF | 1;                        /* PCIe window, for usb.c */
        el2_l1[3] = (u64)el2_io | 3; el2_l1[0] = (u64)el2_low | 3;
    }
    el2_mmu_on((u64)el2_l1, 28 | 1 << 8 | 1 << 10 | 3 << 12 | 1 << 16 | 1ULL << 31 | 1 << 23, 0x4404ff);
    WR(vttbr_el2, s2_l1); WR(vtcr_el2, 28 | 1 << 6 | 1 << 8 | 1 << 10 | 3 << 12 | 1 << 16 | 1ULL << 31);
    if (c == 0) {
        for (int u = 0; u < 2; u++) for (int l = 3; l > 0; l--) { poison[u][l] = raw_page(); fill(poison[u][l], poison_entry(u, l)); }
        kspace.priv = 1; kspace.tg16 = 1; kspace.root = raw_page(); fill(kspace.root, poison_entry(0, 0));
        bspace.priv = 1; bspace.tg16 = 1; bspace.root = raw_page(); fill(bspace.root, poison_entry(0, 0));
    }
    cpus[c].sctlr = SCTLR_RES1; cpus[c].sp = 0; cpus[c].k = &kspace; WR(sctlr_el1, SCTLR_RES1); WR(ttbr1_el1, kspace.root);
    /* VM | FMO IMO | DC (guest MMU off) | TIDCP | TTLB | TVM | RW | TSC */
    WR(hcr_el2, 1ULL | 3 << 3 | 1 << 12 | 1 << 19 | 1 << 20 | 1 << 25 | 1 << 26 | 1ULL << 31); ISB();
}
