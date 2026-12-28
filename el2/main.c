/* EL2 monitor: boot, exception dispatch, PSCI and the VMAPPLE hypercalls. */
#include "mon.h"
#define UART 0xfe201000ULL
static volatile u32 the_lock, serving; static volatile u64 cpu_entry[4], cpu_ctx[4];
void secondary_entry(void);

void putch(char c) { while (MMIO(UART + 0x18) & 1 << 5); MMIO(UART) = (u8)c; con_putc(c); }
void puts_(const char *s) { while (*s) { if (*s == '\n') putch('\r'); putch(*s++); } }
void hex(u64 v) { puts_("0x"); int on = 0; for (int i = 60; i >= 0; i -= 4) { u32 d = v >> i & 15; if (d || on || !i) { on = 1; putch("0123456789abcdef"[d]); } } }
void logkv(const char *k, u64 v) { putch(' '); puts_(k); putch('='); hex(v); }

void lock(void) {
    u32 t = __atomic_fetch_add(&the_lock, 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(&serving, __ATOMIC_ACQUIRE) != t) __asm__ volatile("yield");
}
void unlock(void) { __atomic_store_n(&serving, serving + 1, __ATOMIC_RELEASE); }
/* The USB stick and the virtual disk in front of it: one core at a time (a core may take it again while it holds it). */
static volatile u32 io_owner, io_depth;
void io_lock(void) {
    u32 me = cpuid() + 1;
    if (__atomic_load_n(&io_owner, __ATOMIC_ACQUIRE) == me) { io_depth++; return; }
    u32 free_ = 0; while (!__atomic_compare_exchange_n(&io_owner, &free_, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) { free_ = 0; __asm__ volatile("yield"); }
    io_depth = 1;
}
void io_unlock(void) { if (--io_depth == 0) __atomic_store_n(&io_owner, 0, __ATOMIC_RELEASE); }
int io_trylock(void) {
    u32 me = cpuid() + 1, free_ = 0;
    if (__atomic_load_n(&io_owner, __ATOMIC_ACQUIRE) == me) { io_depth++; return 1; }
    if (!__atomic_compare_exchange_n(&io_owner, &free_, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
    io_depth = 1; return 1;
}

static void dump(Frame *f, const char *why) {
    /* the screen stays macOS's: a fatal stop or a panic takes it back (board.c) */
    puts_("\n[mon] "); puts_(why); logkv("cpu", cpuid()); logkv("esr2", RD(esr_el2)); logkv("far2", RD(far_el2));
    logkv("hpfar", RD(hpfar_el2)); logkv("elr", f->elr); logkv("spsr", f->spsr);
    puts_("\n[mon]"); logkv("esr1", RD(esr_el1)); logkv("far1", RD(far_el1)); logkv("elr1", RD(elr_el1)); logkv("vbar", RD(vbar_el1)); puts_("\n");
    for (int i = 0; i < 31; i++) { if (i % 4 == 0) puts_("  "); logkv("x", i); putch(':'); hex(f->x[i]); if (i % 4 == 3) puts_("\n"); }
    puts_("\n");
}
volatile u32 probing;                                            /* 1: skip a faulting access in EL2, 2: it faulted */
void handle_fatal(Frame *f) { if (probing) { probing = 2; f->elr += 4; return; } dump(f, "fault in EL2"); board_halt(); }
void handle_serror(Frame *f) { dump(f, "SError"); }
void handle_irq(Frame *f) { u64 t0 = RD(cntpct_el0); gic_irq(f); prof_exit(10, t0); }

static void hypercall(Frame *f) {
    u64 fn = f->x[0], r = ~0ULL;
    switch (fn) {
    case 0x84000000: r = 0x10001; break;                        /* PSCI_VERSION */
    case 0x8400000a: r = f->x[1] == 0xc4000003 || f->x[1] == 0x84000008 || f->x[1] == 0x84000009 ? 0 : ~0ULL; break;
    case 0xc4000003: {                                           /* CPU_ON */
        u32 c = f->x[1] & 3;
        LOG("[mon] CPU_ON"); logkv("cpu", f->x[1]); logkv("entry", f->x[2]); LOG("\n");
        cpu_ctx[c] = f->x[3]; cpu_entry[c] = f->x[2]; __asm__ volatile("dsb sy");
        volatile u64 *pen = (volatile u64 *)(0xd8ULL + 8 * c);   /* firmware spin table */
        *pen = (u64)secondary_entry; __asm__ volatile("dc civac, %0\ndsb sy\nsev" ::"r"(pen));
        r = 0; break;
    }
    case 0x84000008: LOG("[mon] SYSTEM_OFF\n"); /* fallthrough */
    case 0x84000009:
        /* Stay here instead of looping, so that a panic can be read on the screen. */
        LOG("\n[mon] macOS asked to restart (see above for the reason).\n"); board_diagnose(); board_halt();
    case 0x77770008:                                             /* the V3D driver: its interrupt, to core 0 and on or off */
        if (f->x[1] == V3D_INTID) { gic_spi(f->x[1], f->x[2] & 1); r = 0; }
        break;
    case 0x77770009:                                             /* the V3D driver: its clock, from the firmware (get, max, on/off, set) */
        if (f->x[2] == 5 && (f->x[1] == 0x30002 || f->x[1] == 0x30004 || f->x[1] == 0x30047 || f->x[1] == 0x38001 || f->x[1] == 0x38002)) {
            io_lock(); r = board_clock(f->x[1], f->x[2], f->x[3]); io_unlock();
        }
        break;
    case 0xc1000000 ... 0xc1000006: case 0xc10000f0:            /* paravirtual PAC keys: nothing to hold; XNU needs x4 kept */
        r = 0; break;
    default: break;
    }
    f->x[0] = r;
}

static void trapped_sysreg(Frame *f, u64 esr) {
    u32 rt = esr >> 5 & 31, rd = esr & 1, n = esr >> 10 & 15, m = esr >> 1 & 15, op1 = esr >> 14 & 7, op2 = esr >> 17 & 7, op0 = esr >> 20 & 3;
    u32 w = 0xd5000000 | rd << 21 | op0 << 19 | op1 << 16 | n << 12 | m << 8 | op2 << 5 | rt;
    u64 pc = f->elr;
    int r = emulate(f, w, (f->spsr & 15) == 0, pc, f->spsr);
    if (r == 1) f->elr = pc + 4;
    else if (!r) { dump(f, "unhandled system register"); hex(w); inject_abort(f, 0, 0, 0, pc, f->spsr); }
}

static u64 mmio(Frame *f, u64 ipa, int wr, u32 bytes, u64 v) {
    static int warned;
    if (wr && bytes < 8) v &= (1ULL << 8 * bytes) - 1;
    if (ipa >> 12 == UART >> 12) {                               /* XNU's serial port, mirrored on the display */
        if (!wr) return MMIO(ipa & ~3ULL);
        MMIO(ipa & ~3ULL) = v; if (ipa == UART) { con_putc(v); board_watch(v); }
        return v;
    }
    if (ipa >= ECAM_PA && ipa < ECAM_PA + 0x20000000) { io_lock(); int ok = vdisk_mmio(ipa, wr, bytes, &v); io_unlock(); if (ok) return v; }
    if (!gic_mmio(ipa, wr, &v)) { v = 0; if (warned++ < 40) { LOG("[mon] unmapped"); logkv(wr ? "write" : "read", ipa); logkv("pc", f->elr); LOG("\n"); } }
    return v;
}
/* Loads and stores ESR_EL2 has no syndrome for: pre/post-indexed and pairs. */
static int mmio_decode(Frame *f, u64 ipa) {
    u32 fsc, w = *(volatile u32 *)guest_va(f->elr, 0, 0, &fsc), rt = w & 31, rn = w >> 5 & 31, rt2 = w >> 10 & 31, sz = w >> 30;
    s64 wb = 0; int ld = w >> 22 & 1;
    if (rn == 31) return 0;
    if ((w & 0x3f200400) == 0x38000400) {                        /* LDR/STR pre/post-indexed */
        if (w >> 23 & 1) return 0;
        wb = (s64)((u64)(w >> 12 & 0x1ff) << 55) >> 55;
        u64 v = mmio(f, ipa, !ld, 1u << sz, rt == 31 ? 0 : f->x[rt]);
        if (ld && rt != 31) f->x[rt] = v;
    } else if ((w & 0x7e000000) == 0x28000000) {                 /* LDP/STP */
        u32 n = sz ? 8 : 4, mode = w >> 23 & 3;
        u64 a = mmio(f, ipa, !ld, n, rt == 31 ? 0 : f->x[rt]), b = mmio(f, ipa + n, !ld, n, rt2 == 31 ? 0 : f->x[rt2]);
        if (ld) { if (rt != 31) f->x[rt] = a; if (rt2 != 31) f->x[rt2] = b; }
        if (mode & 1) wb = ((s64)((u64)(w >> 15 & 0x7f) << 57) >> 57) * n;
    } else return 0;
    f->x[rn] += wb; f->elr += 4; return 1;
}
static void user_stack(u64 fp, u64 pc) {
    u32 fsc;
    for (int i = 0; i < 12 && fp; i++) {
        u64 pa = guest_va(fp, 0, 0, &fsc); if (!pa) break;
        LOG("  user bt"); logkv("fp", fp); logkv("lr", ((u64 *)pa)[1]); LOG("\n"); fp = ((u64 *)pa)[0];
    }
    for (int i = -8; i < 8; i++) { u64 pa = guest_va(pc + 4 * i, 0, 0, &fsc); if (pa) logkv("w", *(u32 *)pa); }
    LOG("\n");
}
/* When XNU says a process crashed, the thread that crashed is the current one: its user registers and stack. */
void crash_report(void) {
    u32 fsc; u64 th = RD(tpidr_el1), pa = th ? guest_va(th + 0xf8, 0, 0, &fsc) : 0; if (!pa) return;
    u64 ss = *(u64 *)pa; pa = ss ? guest_va(ss, 0, 0, &fsc) : 0; if (!pa) return;
    u64 *r = (u64 *)(pa + 8);
    LOG("\n[mon] crash");
    u64 tro = guest_va(th + 0x3d8, 0, 0, &fsc), pr = 0;                  /* thread -> its read-only part -> proc: its name */
    if (tro) { u64 t = *(u64 *)tro, q = t ? guest_va(t + 0x18, 0, 0, &fsc) : 0; if (q) pr = *(u64 *)q; }
    u64 nm = pr ? guest_va(pr + 0x5cc, 0, 0, &fsc) : 0;
    if (nm) { putch(' '); for (int i = 0; i < 16 && ((char *)nm)[i]; i++) putch(((char *)nm)[i]); }
    logkv("pc", r[32]); logkv("lr", r[30]); logkv("sp", r[31]); logkv("far", r[34]); logkv("esr", (u32)r[35]);
    logkv("x0", r[0]); logkv("x1", r[1]); logkv("x8", r[8]); logkv("x16", r[16]); logkv("x19", r[19]); logkv("x20", r[20]); logkv("x21", r[21]); logkv("x22", r[22]); LOG("\n");
    user_stack(r[29], r[32]);
}
static void stage2_abort(Frame *f, u64 esr) {
    u64 far = RD(far_el2), ipa = (RD(hpfar_el2) >> 4 << 12) | (far & 0xfff);
    if (ipa >= 0x800000000ULL) { mmu_abort(f, esr, far); return; }
    if (esr >> 26 == 0x24 && esr >> 24 & 1) {
        u32 rt = esr >> 16 & 31, wr = esr >> 6 & 1, sas = esr >> 22 & 3;
        u64 v = mmio(f, ipa, wr, 1u << sas, wr && rt != 31 ? f->x[rt] : 0);
        if (!wr && rt != 31) f->x[rt] = v;
        f->elr += 4; return;
    }
    if (esr >> 26 == 0x24 && mmio_decode(f, ipa)) return;
    static int n; dump(f, "stage-2 abort without syndrome"); if (n++ > 4) board_halt();
    inject_abort(f, esr >> 26 & ~1ull, 0x10, far, f->elr, f->spsr);
}

static u32 why_of(u64 esr, Frame *f) {                     /* prof.c's reasons */
    u32 ec = esr >> 26 & 63, imm = esr & 0xffff;
    if (ec == 0x16) return imm == 0 ? 0 : imm == 0x800 ? 1 : imm == 0x801 ? 3 : 2;
    if (ec == 0x17) return 0;
    if (ec == 0x18) { u32 op0 = esr >> 20 & 3, n = esr >> 10 & 15, m = esr >> 1 & 15; return op0 == 1 && n == 8 ? 5 : op0 == 3 && (n == 12 || (n == 4 && m == 6)) ? 4 : 6; }
    u64 ipa = (RD(hpfar_el2) >> 4 << 12); (void)f;
    return ipa >= 0x800000000ULL ? 7 : ipa >= ECAM_PA && ipa < ECAM_PA + 0x20000000 ? 8 : 9;
}
static void handle_sync2(Frame *f);
void handle_sync(Frame *f) { u64 t0 = RD(cntpct_el0), esr = RD(esr_el2); u32 why = why_of(esr, f); handle_sync2(f); prof_exit(why, t0); }
static void handle_sync2(Frame *f) {
    u64 esr = RD(esr_el2); u32 ec = esr >> 26 & 63, imm = esr & 0xffff;
    switch (ec) {
    case 0x16:
        if (imm == 0) hypercall(f);
        else if (imm == 0x800) {                                 /* undefined instruction at EL0 */
            u64 pc = RD(elr_el1), spsr = RD(spsr_el1); u32 fsc = 0; u64 pa = guest_va(pc, 0, 0, &fsc);
            u32 w = pa ? *(volatile u32 *)pa : 0; u64 back = f->elr, bs = f->spsr;
            /* XNU may already have retired this page and left the TLB entry for later: run it again so that it faults. */
            if (!pa) mmu_forget(pc);
            int r = pa ? emulate(f, w, 1, pc, spsr) : 1;
            { int tramp_refill(u64 pc); if (pa && !w && !r && tramp_refill(pc)) r = 1; }       /* a trampoline's page came back from disk */
            /* A valid instruction reported as undefined: the CPU fetched something older. Clean the page and run it again, once. */
            /* On the Pi this happens: the CPU still runs an older copy of the code (an old translation of the address, or
             * old lines in the instruction cache). Drop both and run it again, a few times, before letting XNU kill it. */
            static u64 again; static u32 stale, tries;
            if (!r && w) {
                if (again != pc) { again = pc; tries = 0; }
                if (tries++ < 6) { if (stale++ < 20) { LOG("[mon] stale code?"); logkv("pc", pc); logkv("insn", w); LOG("\n"); } mmu_forget(pc); mmu_refetch(pa); r = 1; }
            }
            if (r == 1) { f->elr = RD(elr_el1); f->spsr = RD(spsr_el1); }
            else if (!r) {                                       /* not ours: let XNU deliver SIGILL */
                static int n; if (n++ < 60) { LOG("[mon] EL0 undefined"); logkv("insn", w); logkv("pc", pc); logkv("pa", pa); logkv("ttbr0", mmu_sysreg_read(R_TTBR0)); LOG("\n"); if (n < 4) { dump(f, "user registers"); user_stack(f->x[29], pc); } }
                f->elr = back + 4; f->spsr = bs;
            }
        } else if (imm == 0x801) {                               /* el1/display.c: 0 describes the framebuffer, 1 takes it over */
            if (f->x[0] == 1) con_show(0);
            f->x[0] = fb_base; f->x[1] = (u64)fb_h << 32 | fb_w; f->x[2] = fb_pitch;
        } else if (imm >= 0x1000 && imm - 0x1000 < *(u32 *)HVCTAB_PA) {
            u64 pc = f->elr - 4; u32 w = ((u32 *)HVCTAB_PA)[1 + imm - 0x1000]; { extern u32 khvc[4096]; khvc[(imm - 0x1000) & 4095]++; }
            int r = emulate(f, w, 0, pc, f->spsr);
            if (!r) { dump(f, "kernel instruction not emulated"); hex(w); LOG("\n"); board_halt(); }
        } else { dump(f, "bad HVC"); board_halt(); }
        break;
    case 0x17: hypercall(f); f->elr += 4; break;
    case 0x18: trapped_sysreg(f, esr); break;
    case 0x20: case 0x24: stage2_abort(f, esr); break;
    default: dump(f, "unexpected exception"); board_halt();
    }
}

void el2_main(u64 c) {
    if (c == 0) board_early();
    /* XNU's reset code runs with its MMU off; HCR_EL2.DC keeps those accesses cacheable and coherent. */
    mmu_init_cpu(c);
    if (c == 0) { con_start(); LOG("\n[mon] malum-pi4 v7 monitor, EL2"); logkv("midr", RD(midr_el1)); logkv("mmfr0", RD(id_aa64mmfr0_el1)); logkv("cntfrq", RD(cntfrq_el0)); logkv("hz", timer_hz); logkv("fb", fb_base); logkv("w", fb_w); logkv("h", fb_h); board_status();
#ifdef GPU_TEST                                                 /* gpu/boot: test the graphics processor instead of starting macOS */
        void gpu_test(void); gpu_test(); board_halt();
#endif
        if (!board_unpack()) { LOG("[mon] macos15.bin is missing, damaged, or from another version: copy both files again\n"); board_halt(); } if (*(u32 *)(HVCTAB_PA + 0xffc)) vdisk_init(); }
    WR(cptr_el2, 0x33ff); WR(hstr_el2, 0); WR(mdcr_el2, 0); WR(cpacr_el1, 3 << 20); WR(vpidr_el2, RD(midr_el1)); WR(vmpidr_el2, 0x80000000 | c);
    gic_init_cpu(c); ISB();
    enter_guest(c ? cpu_entry[c] : KENTRY_PA, c ? cpu_ctx[c] : BOOTARGS_PA);
}
