/* Where the time goes, for the log on the stick: every core's own timer samples what the guest was doing 100 times a
 * second (user code, kernel, or waiting in WFI), and every exit to the monitor is timed by its reason. */
#include "mon.h"
enum { P_HVC, P_UNDEF, P_KEMUL, P_DSP, P_ICC, P_TLBI, P_SYSREG, P_SHADOW, P_DISK, P_MMIO, P_IRQ, P_N };
static const char *const pname[P_N] = {"hvc", "user-emul", "kernel-emul", "display", "gic-regs", "tlbi", "sysregs", "page-faults", "disk", "mmio", "irq"};
u32 khvc[4096];                                                             /* main.c: kernel instructions emulated, by table index */
static u64 ptime[4][P_N], pcount[4][P_N], samp[4][3];
#define HOT 64
static struct { u64 pc, n; } hot[2][HOT];
void prof_exit(u32 why, u64 t0) { u32 c = cpuid(); ptime[c][why] += RD(cntpct_el0) - t0; pcount[c][why]++; }
static void hot_add(int k, u64 pc) {
    u32 h = (u32)(pc * 0x9e3779b97f4a7c15ULL >> 58) & (HOT - 1);
    for (u32 i = 0; i < 8; i++) { u32 j = (h + i) & (HOT - 1); if (hot[k][j].pc == pc) { hot[k][j].n++; return; } if (!hot[k][j].pc) { hot[k][j].pc = pc; hot[k][j].n = 1; return; } }
    hot[k][h].pc = pc; hot[k][h].n = 1;                                      /* full: the newest wins */
}
void prof_sample(Frame *f) {
    u32 c = cpuid(), el = f->spsr >> 2 & 3, fsc;
    if (el == 0) { samp[c][0]++; if (c == 0) hot_add(1, f->elr & ~0xfffULL); return; }
    u64 pa = guest_va(f->elr - 4, 0, 0, &fsc);
    if (pa && *(volatile u32 *)pa == 0xd503207f) { samp[c][2]++; return; }                  /* just woken from WFI */
    samp[c][1]++; if (c == 0) hot_add(0, f->elr & ~0xffULL);
}
static void logdec(u64 v) { char b[24]; int i = 0; do b[i++] = (char)('0' + v % 10); while (v /= 10); while (i) putch(b[--i]); }
static u32 pct(u64 a, u64 b) { return b ? (u32)(a * 1000 / b) : 0; }                      /* tenths of a percent */
static void tenths(const char *k, u32 v) { LOG(" "); LOG(k); LOG("="); logdec(v / 10); LOG("."); logdec(v % 10); LOG("%"); }
void prof_report(u64 ticks) {
    u64 s[3] = {0}, t[P_N] = {0}, n[P_N] = {0}, all = 0;
    for (u32 c = 0; c < 4; c++) { for (u32 i = 0; i < 3; i++) { s[i] += samp[c][i]; samp[c][i] = 0; } for (u32 i = 0; i < P_N; i++) { t[i] += ptime[c][i]; n[i] += pcount[c][i]; ptime[c][i] = pcount[c][i] = 0; } }
    u64 tot = s[0] + s[1] + s[2], mon = 0; for (u32 i = 0; i < P_N; i++) mon += t[i];
    all = ticks * 4;                                                         /* counter ticks on 4 cores */
    LOG("\n[mon] time"); tenths("user", pct(s[0], tot)); tenths("kernel", pct(s[1], tot)); tenths("idle", pct(s[2], tot)); tenths("monitor", pct(mon, all));
    LOG("\n[mon] monitor");
    for (u32 i = 0; i < P_N; i++) if (n[i]) { tenths(pname[i], pct(t[i], all)); LOG("/"); logdec(n[i] * RD(cntfrq_el0) / (ticks ? ticks : 1)); LOG("ps"); }
    extern u64 fault_kind[6], tlbi_kind[3];
    LOG("\n[mon] faults kernel-data="); logdec(fault_kind[0]); LOG(" kernel-code="); logdec(fault_kind[1]); LOG(" user-data="); logdec(fault_kind[2]);
    LOG(" user-code="); logdec(fault_kind[3]); LOG(" to-macos="); logdec(fault_kind[4]);
    { extern u64 shared_tables(void), pool_resets(void), pool_used(void); LOG(" shared-tables="); logdec(shared_tables()); LOG(" pool-tables="); logdec(pool_used()); LOG(" pool-resets="); logdec(pool_resets()); } LOG(" tlbi-range="); logdec(tlbi_kind[0]); LOG(" tlbi-all="); logdec(tlbi_kind[1]); LOG(" tlbi-page="); logdec(tlbi_kind[2]);
    for (u32 i = 0; i < 6; i++) fault_kind[i] = 0; for (u32 i = 0; i < 3; i++) tlbi_kind[i] = 0;
    LOG("\n[mon] kernel-emul");
    for (int r = 0; r < 6; r++) {
        u32 b = 0; for (u32 i = 1; i < 4096; i++) if (khvc[i] > khvc[b]) b = i;
        if (!khvc[b]) break;
        logkv("insn", ((u32 *)HVCTAB_PA)[1 + b]); LOG("*"); logdec(khvc[b]); khvc[b] = 0;
    }
    for (u32 i = 0; i < 4096; i++) khvc[i] = 0;
    for (int k = 0; k < 2; k++) {
        LOG(k ? "\n[mon] busy user pages" : "\n[mon] busy kernel code");
        for (int r = 0; r < 10; r++) {
            u32 b = 0; for (u32 i = 1; i < HOT; i++) if (hot[k][i].n > hot[k][b].n) b = i;
            if (!hot[k][b].n) break;
            logkv("pc", hot[k][b].pc); LOG("*"); logdec(hot[k][b].n); hot[k][b].n = 0;
        }
        for (u32 i = 0; i < HOT; i++) hot[k][i].pc = hot[k][i].n = 0;
    }
    LOG("\n");
}
