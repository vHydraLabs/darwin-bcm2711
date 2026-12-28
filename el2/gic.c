/* A GICv3 for XNU on top of the Pi 4's GIC-400 (GICv2).
 * EL2 acknowledges every physical interrupt, drops its priority, and keeps it active until XNU's EOI. */
#include "mon.h"
#define GICD 0xff841000ULL
#define GICC 0xff842000ULL
#define TIMER 27
#define HEART 26 /* EL2's own timer: 100 times a second */
#define SR(op0, op1, n, m, op2) (((op0) & 1) << 14 | (op1) << 11 | (n) << 7 | (m) << 3 | (op2))
#define QLEN 256
static struct { u16 q[QLEN]; u32 head, tail, active, fiq, fiq_active, pmr, grp0, grp1, ctlr; } vc[4];

static u32 v_on, v_pend, v_act;                                             /* interrupts 256..287: only for our own devices */
static u32 kept, sgi_sent[4], sgi_got[4], wakes[4];
#define VIRT 256u
static void update(u32 c) {
    if (c == 0) for (u32 r = v_pend & v_on & ~v_act; r; r &= r - 1) { u32 b = __builtin_ctz(r); v_pend &= ~(1u << b); v_act |= 1u << b; vc[0].q[vc[0].tail++ % QLEN] = VIRT + b; }
    u64 h = RD(hcr_el2) & ~(3ULL << 6);
    if (vc[c].head != vc[c].tail && !vc[c].active && vc[c].grp1 && vc[c].pmr) h |= 1 << 7;
    if (vc[c].fiq && !vc[c].fiq_active && vc[c].grp0 && vc[c].pmr) h |= 1 << 6;
    WR(hcr_el2, h); ISB();
}
void gic_msi(u32 id) { if (id - VIRT < 32) { v_pend |= 1u << (id - VIRT); update(cpuid()); } }
/* A device's interrupt for macOS: delivered to core 0, which passes it on through the emulated GIC. */
void gic_spi(u32 id, int on) {
    if (id < 32 || id >= 1020) return;
    u64 t = GICD + 0x800 + (id & ~3u); u32 sh = (id & 3) * 8; MMIO(t) = (MMIO(t) & ~(0xffu << sh)) | 1u << sh;
    MMIO(GICD + (on ? 0x100 : 0x180) + id / 32 * 4) = 1u << (id & 31);
}
void gic_init_cpu(u32 c) {
    if (c == 0) {
        MMIO(GICD) = 0;
        u32 lines = ((MMIO(GICD + 4) & 31) + 1) * 32;
        for (u32 i = 32; i < lines; i += 32) { MMIO(GICD + 0x180 + i / 8) = ~0u; MMIO(GICD + 0x80 + i / 8) = ~0u; }
        for (u32 i = 32; i < lines; i += 4) { MMIO(GICD + 0x400 + i) = 0xa0a0a0a0; MMIO(GICD + 0x800 + i) = 0x01010101; }
        MMIO(GICD) = 3;
    }
    MMIO(GICD + 0x80) = ~0u;
    for (u32 i = 0; i < 32; i += 4) MMIO(GICD + 0x400 + i) = 0xa0a0a0a0;
    MMIO(GICD + 0x180) = 0xffff0000 & ~(1u << TIMER); MMIO(GICD + 0x100) = 0xffff | 1u << TIMER | 1u << HEART;   /* the timer: each core's own */
    MMIO(GICC + 4) = 0xff; MMIO(GICC + 8) = 0;
    MMIO(GICC) = 7 | 3 << 9;           /* both groups (the view decides which exist), AckCtl, split EOI/deactivate */
    vc[c].head = vc[c].tail = vc[c].active = vc[c].fiq = vc[c].fiq_active = 0;
    /* macOS's clock starts at 0 when its kernel does, as after iBoot: the virtual counter is offset by the time the Pi and
     * this monitor took to get here. With the counter of power-on, the kernel set its boot time that much after the zero of
     * its clock, and every timer of an app that mixes the two (WallpaperAgent's) went off at once: no wallpaper. */
    static u64 voff; if (c == 0) voff = RD(cntpct_el0);
    WR(cnthctl_el2, 3); WR(cntvoff_el2, voff);
    WR(cnthp_tval_el2, timer_hz / 100); WR(cnthp_ctl_el2, 1);            /* every core: prof.c samples on it */
}
void gic_irq(Frame *f) {
    u32 c = cpuid(); int beat = 0;
    for (int n = 0; n < 8; n++) {
        u32 iar = MMIO(GICC + 0xc), id = iar & 0x3ff;
        if (id >= 1020) break;
        MMIO(GICC + 0x10) = iar;
        if (id == HEART) { WR(cnthp_tval_el2, timer_hz / 100); ISB(); MMIO(GICC + 0x1000) = iar; beat = 1; }
        else if (id == TIMER) vc[c].fiq = 1;
        else { if (id < 16) sgi_got[c]++; vc[c].q[vc[c].tail % QLEN] = iar; vc[c].tail++; }
    }
    update(c);
    if (!beat) return;
    prof_sample(f); if (c) return;
    static u32 beats; if (io_trylock()) { usb_poll(); io_unlock(); }   /* keyboards and mice; busy: the disk's own wait takes their reports */
    if (++beats % 100) return;
    io_lock(); vdisk_tick(); io_unlock(); board_tick(f);                    /* once a second */
}
int gic_sysreg(u32 k, int read, u64 *v) {
    u32 c = cpuid();
    switch (k) {
    case SR(3, 0, 12, 8, 0): *v = 1023; if (vc[c].fiq && !vc[c].fiq_active) { vc[c].fiq_active = 1; *v = TIMER; } break;
    case SR(3, 0, 12, 8, 1): if (vc[c].fiq_active) { vc[c].fiq = vc[c].fiq_active = 0; MMIO(GICC + 0x1000) = TIMER; } break;
    case SR(3, 0, 12, 12, 0):
        *v = 1023;
        if (vc[c].head != vc[c].tail && !vc[c].active) { vc[c].active = vc[c].q[vc[c].head++ % QLEN] | 1u << 31; *v = vc[c].active & 0x3ff; }
        break;
    case SR(3, 0, 12, 12, 1): if (vc[c].active) { u32 id = vc[c].active & 0x3ff; if (id - VIRT < 32) v_act &= ~(1u << (id - VIRT)); else MMIO(GICC + 0x1000) = vc[c].active & 0x1fff; vc[c].active = 0; } break;
    case SR(3, 0, 12, 11, 5): {
        u32 id = *v >> 24 & 15, targets = *v >> 40 & 1 ? 1 << 24 : (u32)(*v & 15) << 16;
        sgi_sent[c]++; __asm__ volatile("dsb sy"); MMIO(GICD + 0xf00) = targets | 1 << 15 | id; break;
    }
    case SR(3, 0, 4, 6, 0): if (read) *v = vc[c].pmr; else vc[c].pmr = *v; break;
    case SR(3, 0, 12, 12, 4): if (read) *v = vc[c].ctlr | 4 << 8; else vc[c].ctlr = *v & 3; break;
    case SR(3, 0, 12, 12, 5): if (read) *v = 7; break;
    case SR(3, 0, 12, 12, 6): if (read) *v = vc[c].grp0; else vc[c].grp0 = *v & 1; break;
    case SR(3, 0, 12, 12, 7): if (read) *v = vc[c].grp1; else vc[c].grp1 = *v & 1; break;
    case SR(3, 0, 12, 8, 3): case SR(3, 0, 12, 12, 3): if (read) *v = 0; break;
    default: return 0;
    }
    update(c); return 1;
}
/* Distributor at VGIC_PA, four 128 KiB redistributors at +0x100000. */
int gic_mmio(u64 ipa, int write, u64 *v) {
    u64 o = ipa - VGIC_PA; u32 val = *v;
    if (o < 0x10000) {
        if (o == 0) { if (!write) *v = 0x37; return 1; }                               /* ARE, all groups on */
        if (o == 4) { *v = VIRT / 32 | 9 << 19; return 1; }
        if (o == 0xffe8) { *v = 0x3b; return 1; }
        if (o >= 0x6000 && o < 0x8000) {
            u32 id = (o - 0x6000) / 8;
            if (o & 4 || id < 32 || id >= VIRT) { if (!write) *v = 0; return 1; }
            u64 a = GICD + 0x800 + (id & ~3u); u32 s = (id & 3) * 8, t = MMIO(a);
            if (write) MMIO(a) = (t & ~(0xffu << s)) | (1u << (val & 3)) << s;
            else { t = t >> s & 0xff; *v = t ? __builtin_ctz(t) : 0; }
            return 1;
        }
        if (o >= 0x80 && o < 0xd00) {                                                  /* registers of the numbers above */
            u32 base = o >= 0xc00 ? 0xc00 : o >= 0x400 ? 0x400 : o & ~0x7fu, id = (o - base) * (o >= 0xc00 ? 4 : 1);
            if (o >= 0x400 ? id >= VIRT : o - base >= VIRT / 8) {
                if (!write) *v = base == 0x100 || base == 0x180 ? v_on : base == 0x200 || base == 0x280 ? v_pend : base == 0x300 || base == 0x380 ? v_act : 0;
                else if (o - base == VIRT / 8) { if (base == 0x100) v_on |= val; else if (base == 0x180) {
                    /* Switched off while being served: macOS had it paused and drops this one. A message is not repeated by itself, so keep it for when it is on again. */
                    v_on &= ~val; if (v_act & val) { v_pend |= v_act & val; if (!kept++) LOG("[mon] interrupt kept\n"); }
                } else if (base == 0x200) v_pend |= val; else if (base == 0x280) v_pend &= ~val; update(cpuid()); }
                return 1;
            }
        }
        if (o >= 0x80 && o < 0xd00 && !(o >= 0x800 && o < 0xc00)) { if (write) MMIO(GICD + o) = val; else *v = MMIO(GICD + o); return 1; }
        if (!write) *v = 0;
        return 1;
    }
    if (o >= 0x100000 && o < 0x180000) {
        u32 cpu = (o - 0x100000) >> 17, r = o & 0x1ffff;
        if (r == 8) { *v = cpu << 8 | (cpu == 3) << 4 | (u64)cpu << 32; return 1; }
        if (r == 0xc) { *v = cpu; return 1; }
        if (r == 0xffe8) { *v = 0x3b; return 1; }
        if (r >= 0x10080 && r < 0x10c08) {
            /* Banked in GICv2: valid for the CPU doing the access. The group and SGI enables stay ours. */
            u32 d = r - 0x10000;
            if (d == 0x80) { if (!write) *v = 0x81ffffff; return 1; }
            if (write) { if (d == 0x180) val &= 0xffff0000 & ~(1u << HEART); MMIO(GICD + d) = val; } else *v = MMIO(GICD + d);
            return 1;
        }
        if (!write) *v = 0;
        return 1;
    }
    if (o >= 0x1e0000 && o < 0x1e1000) { if (!write) *v = (o & 0xfff) == 8 ? 1u << 31 | VIRT << 16 | 32 : 0; else if ((o & 0xfff) == 0x40) gic_msi(val); return 1; }   /* GICv2m MSI frame */
    if (o >= 0x1f0000 && o < 0x1f1000) {                       /* PL031 clock: the Pi has none; seconds since the build */
        u32 r = o & 0xfff; static const u8 id[8] = {0x31, 0x10, 0x04, 0, 0x0d, 0xf0, 0x05, 0xb1};
        if (!write) *v = r == 0 ? build_epoch + RD(cntpct_el0) / timer_hz : r == 0xc ? 1 : r >= 0xfe0 ? id[(r - 0xfe0) / 4] : 0;
        return 1;
    }
    return 0;
}
void gic_debug(void) {
    LOG("\n[mon] ipi"); for (int i = 0; i < 4; i++) { logkv("sent", sgi_sent[i]); logkv("got", sgi_got[i]); logkv("q", vc[i].tail - vc[i].head); logkv("act", vc[i].active); } LOG("\n"); logkv("kept", kept); logkv("v_on", v_on); logkv("v_pend", v_pend); logkv("v_act", v_act); logkv("active", vc[0].active); logkv("queued", vc[0].tail - vc[0].head); logkv("pmr", vc[0].pmr); logkv("grp1", vc[0].grp1); logkv("fiq", vc[0].fiq | vc[0].fiq_active << 1); }
