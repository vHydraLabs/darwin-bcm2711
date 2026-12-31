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
#define KERNPROC 0xfffffe0007826560ULL
#define P_COMM 0x5cc
static int kread(u64 va, void *out, u32 n) {
    for (u32 i = 0; i < n; ) {
        u32 fsc = 0; u64 pa = guest_va(va + i, 0, 0, &fsc); if (!pa) return 0;
        u32 k = 0x1000 - ((va + i) & 0xfff); if (k > n - i) k = n - i;
        for (u32 j = 0; j < k; j++) ((u8 *)out)[i + j] = *(volatile u8 *)(pa + j);
        i += k;
    }
    return 1;
}
/* Which process each sample was in: TPIDR_EL1 is XNU's current thread; thread->t_tro (0x3d8)->tro_proc (0x18). */
#define NPC 48
static struct { char nm[17]; u32 n[2]; u64 at[2][4]; } pcpu[4][NPC];   /* at: a few recent pc of its user and kernel samples */
/* Boot milestones: the first sample seen in each of these processes, in counter ticks since power-on. */
static const char *const mile[] = {"launchd", "WindowServer", "loginwindow", "Dock", "Finder", "WallpaperAgent", "SystemUIServer", "ControlCenter"};
#define NMILE (sizeof mile / sizeof *mile)
static u64 mile_t[NMILE];
static void milestone(const char *nm) {
    for (u32 i = 0; i < NMILE; i++) {
        if (mile_t[i]) continue;
        const char *a = mile[i]; int k = 0; while (a[k] && a[k] == nm[k]) k++;
        if (!a[k] && !nm[k]) { mile_t[i] = RD(cntpct_el0) | 1; return; }
    }
}
static void proc_add(u32 c, int kern, u64 pc) {
    u64 t = RD(tpidr_el1), tro = 0, p = 0; char nm[17];
    if (t >> 40 != 0xfffffe || !kread(t + 0x3d8, &tro, 8) || tro >> 40 != 0xfffffe || !kread(tro + 0x18, &p, 8) || p >> 40 != 0xfffffe || !kread(p + P_COMM, nm, 16)) return;
    nm[16] = 0; milestone(nm); u32 h = 0; for (int i = 0; i < 16 && nm[i]; i++) h = h * 31 + (u8)nm[i];
    for (u32 i = 0; i < NPC; i++) {
        u32 j = (h + i) % NPC; char *q = pcpu[c][j].nm; int same = 1;
        if (!q[0]) for (int k = 0; k < 17; k++) q[k] = nm[k];
        else for (int k = 0; k < 17; k++) { if (q[k] != nm[k]) { same = 0; break; } if (!q[k]) break; }
        if (same) { pcpu[c][j].at[kern][pcpu[c][j].n[kern] & 3] = pc; pcpu[c][j].n[kern]++; return; }
    }
}
void prof_sample(Frame *f) {
    u32 c = cpuid(), el = f->spsr >> 2 & 3, fsc;
    if (el == 0) { samp[c][0]++; if (c == 0) hot_add(1, f->elr & ~0xfffULL); proc_add(c, 0, f->elr); return; }
    u64 pa = guest_va(f->elr - 4, 0, 0, &fsc);
    if (pa && *(volatile u32 *)pa == 0xd503207f) { samp[c][2]++; return; }                  /* just woken from WFI */
    samp[c][1]++; if (c == 0) hot_add(0, f->elr & ~0xffULL); proc_add(c, 1, f->elr);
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
    for (u32 i = 0; i < P_N; i++) if (n[i]) { tenths(pname[i], pct(t[i], all)); LOG("/"); logdec(n[i] * timer_hz / (ticks ? ticks : 1)); LOG("ps"); }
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
    /* Seconds from power-on to when each of these processes was first seen, in a sample or in the 2-minute process list
 * (0: not yet). The list makes it at most 2 minutes late for a process that never runs while sampled. */
    { u64 hz = timer_hz; LOG("\n[mon] boot seconds now="); logdec(RD(cntpct_el0) / hz);
      for (u32 i = 0; i < NMILE; i++) { LOG(" "); LOG(mile[i]); LOG("="); logdec(mile_t[i] / hz); } }
    { void vinput_debug(void); vinput_debug(); }   /* keys and mouse moves that reached macOS, reports from USB */
    /* Busy processes: samples in each, user+kernel, of all cores (100 a second each). */
    LOG("\n[mon] busy processes");
    u64 top_at[3][2][4] = {{{0}}};
    for (int r = 0; r < 14; r++) {
        u32 bc = 0, bi = 0, bn = 0;
        for (u32 c = 0; c < 4; c++) for (u32 i = 0; i < NPC; i++) if (pcpu[c][i].n[0] + pcpu[c][i].n[1] > bn) { bn = pcpu[c][i].n[0] + pcpu[c][i].n[1]; bc = c; bi = i; }
        if (!bn) break;
        char *nm = pcpu[bc][bi].nm; u32 u = 0, kk = 0;
        for (u32 c = 0; c < 4; c++) for (u32 i = 0; i < NPC; i++) {
            char *q = pcpu[c][i].nm; int same = q[0] != 0;
            for (int k = 0; same && k < 17; k++) { if (q[k] != nm[k]) same = 0; else if (!q[k]) break; }
            if (same && !(c == bc && i == bi)) { u += pcpu[c][i].n[0]; kk += pcpu[c][i].n[1]; pcpu[c][i].n[0] = pcpu[c][i].n[1] = 0; }
        }
        u += pcpu[bc][bi].n[0]; kk += pcpu[bc][bi].n[1];
        if (r < 3) for (u32 k = 0; k < 2; k++) for (u32 i = 0; i < 4 && i < pcpu[bc][bi].n[k]; i++) top_at[r][k][i] = pcpu[bc][bi].at[k][i];
        pcpu[bc][bi].n[0] = pcpu[bc][bi].n[1] = 0;
        LOG(" "); LOG(nm); LOG("="); logdec(u); LOG("+"); logdec(kk);
    }
    for (u32 c = 0; c < 4; c++) for (u32 i = 0; i < NPC; i++) { pcpu[c][i].nm[0] = 0; pcpu[c][i].n[0] = pcpu[c][i].n[1] = 0; }
    /* The three busiest: where a few of their last samples were, user then kernel. */
    for (u32 r = 0; r < 3; r++) { LOG("\n[mon] busy process "); logdec(r + 1);
        for (u32 k = 0; k < 2; k++) for (u32 i = 0; i < 4; i++) if (top_at[r][k][i]) logkv(k ? "k" : "u", top_at[r][k][i]); }
    LOG("\n");
}

/* The processes macOS has, by name, from the kernel's list (xnu-11417 24G90: kernproc, proc.p_list, p_comm). Read
 * through the guest's own tables; the list can change while we walk it, so every step is checked and bounded. */
void ps_report(void) {
    u64 p = 0; char nm[18]; int n = 0;
    if (!kread(KERNPROC, &p, 8) || !kread(p + P_COMM, nm, 17)) return;
    nm[17] = 0; if (nm[0] != 'k' || nm[1] != 'e' || nm[2] != 'r') { LOG("[mon] ps: no kernel_task\n"); return; }
    LOG("[mon] ps");
    for (int i = 0; i < 1500 && p >> 40 == 0xfffffe; i++) {
        if (!kread(p + P_COMM, nm, 17)) break;
        nm[17] = 0; if (i) { putch(' '); LOG(nm); n++; nm[16] = 0; milestone(nm); }
        u64 prev; if (!kread(p + 8, &prev, 8) || prev < 0xfffffe0010000000ULL) break;
        p = prev;
    }
    LOG(" ("); logdec(n); LOG(")\n");
}
