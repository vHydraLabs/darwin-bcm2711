/* What the Pi's firmware leaves to us: serial pins and clock, a framebuffer with a text console, and
 * unpacking the SD card payload. board_early() runs with the MMU off, so its mailbox buffer is uncached. */
#include "mon.h"
#include "font.h"
#include "logo.h"
#define GPIO 0xfe200000ULL
#define MBOX 0xfe00b880ULL
#define UART 0xfe201000ULL
#define COLS 256
#define ROWS 80
u64 fb_base, fb_size, build_epoch = 1766600000; u32 fb_w, fb_h, fb_pitch; static u32 cols, rows, top, cx, cy, con_lock;     /* text goes in rows top..rows-1, the logo above */
void board_halt(void);
u32 con_on; static u32 hidden;                                                /* macOS draws on the screen itself (el1/display.c) */
static u8 cell[ROWS][COLS];
static u32 disp_w, disp_h;
static u32 mb[40] __attribute__((aligned(64)));

static int mbox(void) {
    u32 msg = (u32)(u64)mb | 0xc0000000 | 8;
    __asm__ volatile("dsb sy");
    for (u32 t = 0; MMIO(MBOX + 0x18) & 1u << 31; t++) if (t > 10000000) return 0;
    MMIO(MBOX + 0x20) = msg;
    for (u32 t = 0; t < 200000000; t++) if (!(MMIO(MBOX + 0x18) & 1u << 30) && MMIO(MBOX) == msg) return *(volatile u32 *)&mb[1] == 0x80000000;
    return 0;
}
static void uart_init(void) {
    /* PL011 on GPIO 14/15 (ALT0) without pulls; detach it from the Bluetooth chip on 32/33. */
    MMIO(GPIO + 4) = (MMIO(GPIO + 4) & ~(077u << 12)) | 044u << 12;
    MMIO(GPIO + 12) &= ~(077u << 6);
    MMIO(GPIO + 0xe4) &= ~(15u << 28);
    static const u32 clk[] = {36, 0, 0x38002, 12, 8, 2, 48000000, 0, 0};    /* UART clock = 48 MHz */
    for (u32 i = 0; i < 9; i++) mb[i] = clk[i];
    mbox();
    MMIO(UART + 0x30) = 0; MMIO(UART + 0x44) = 0x7ff; MMIO(UART + 0x38) = 0;
    MMIO(UART + 0x24) = 26; MMIO(UART + 0x28) = 3;                            /* 115200 baud */
    MMIO(UART + 0x2c) = 0x70; MMIO(UART + 0x30) = 0x301;
}
static void fb_init(void) {
    static const u32 ask[] = {32, 0, 0x40003, 8, 0, 0, 0, 0};                 /* the display's own size */
    for (u32 i = 0; i < 8; i++) mb[i] = ask[i];
    u32 w = 0, h = 0; if (mbox()) { w = mb[5]; h = mb[6]; }
    disp_w = w; disp_h = h;
    /* macOS draws every frame with the CPU unless gpu/ works: 1152x648 is 2.8 times fewer pixels than 1080p (1280x720
     * was 2.25), still 16:9 and a multiple of 16 wide, and the Pi's display hardware scales it up to whatever the display shows. */
    (void)w; (void)h; w = 1152; h = 648;
    u32 req[] = {120, 0, 0x48003, 8, 0, w, h, 0x48004, 8, 0, w, h, 0x48005, 4, 0, 32, 0x48006, 4, 0, 0,
                 0x40001, 8, 0, 4096, 0, 0x40008, 4, 0, 0, 0};
    for (u32 i = 0; i < 30; i++) mb[i] = req[i];
    if (!mbox() || !mb[23] || mb[15] != 32) return;
    fb_w = mb[5]; fb_h = mb[6]; fb_pitch = mb[28]; fb_base = mb[23] & 0x3fffffff; fb_size = mb[24];
    if (!fb_pitch) fb_pitch = fb_w * 4;
    cols = fb_w / 8 < COLS ? fb_w / 8 : COLS; rows = fb_h / 16 < ROWS ? fb_h / 16 : ROWS;
    top = (fb_h >= 1000 ? LOGO_H + 60 : LOGO_H / 2 + 30) / 16 + 1;
}
/* The firmware may have booted from USB: put PCIe, and with it the USB controller, back in reset so that it cannot write
 * to memory any more (BRCM STB RGR1_SW_INIT_1: bridge reset, PERST#). */
static void pcie_off(void) {
    probing = 1; ISB();
    u32 v = MMIO(0xfd509210); __asm__ volatile("dsb sy\nisb");
    if (probing == 1) { MMIO(0xfd509210) = v | 3; __asm__ volatile("dsb sy\nisb"); }
    probing = 0;
}
u64 timer_hz = 24000000;
/* macOS counts time in ticks of a 24 MHz counter, as on Apple's chips: its Swift code turns nanoseconds into ticks with
 * that rate written in (3/125), whatever the device tree says. At the Pi's 54 MHz every Swift timer (Task.sleep,
 * the watchdogs of WallpaperAgent) went off at once, and the wallpaper was thrown away. The Pi's counter runs off its
 * 54 MHz crystal through a prescaler the firmware leaves at 1:1 (0x80000000): 2^31 * 24/54 makes it 24 MHz.
 * The 1 MHz system timer then says what rate the counter really has. */
static void timer_24mhz(void) {
    MMIO(0xff800008) = 954437177;
    u32 t0 = MMIO(0xfe003004); u64 c0 = RD(cntpct_el0);
    while (MMIO(0xfe003004) - t0 < 20000) ;
    u64 hz = (RD(cntpct_el0) - c0) * 50; timer_hz = (hz + 500000) / 1000000 * 1000000;
}
void board_early(void) { timer_24mhz(); uart_init(); fb_init(); pcie_off(); }

static void draw(u32 x, u32 y, u8 c) {
    if (cell[y][x] == c) return;
    cell[y][x] = c; const u8 *g = font[c < 32 || c > 127 ? 0 : c - 32];
    for (u32 j = 0; j < 16; j++) {
        volatile u32 *p = (volatile u32 *)(fb_base + (u64)(y * 16 + j) * fb_pitch + x * 32);
        for (u32 i = 0; i < 8; i++) p[i] = g[j / 2] >> i & 1 ? 0xffd8d8d8 : 0xff000000;
    }
}
void con_start(void) {                                                       /* after the MMU is on */
    if (!fb_base) return;
    for (u32 y = 0; y < fb_h; y++) for (u32 x = 0; x < fb_w; x++) ((volatile u32 *)(fb_base + (u64)y * fb_pitch))[x] = 0xff000000;
    for (u32 y = 0; y < ROWS; y++) for (u32 x = 0; x < COLS; x++) cell[y][x] = ' ';
    u32 half = fb_h < 1000, lw = LOGO_W >> half, lh = LOGO_H >> half, x0 = (fb_w - lw) / 2, y0 = (top * 16 - lh) / 2;
    for (u32 y = 0; y < lh; y++) for (u32 x = 0; x < lw; x++) {
        u32 v = 0, n = 1 + half; for (u32 j = 0; j < n; j++) for (u32 i = 0; i < n; i++) { u32 u = x * n + i; v += logo[y * n + j][u / 2] >> (u & 1 ? 0 : 4) & 15; }
        v = v * 17 / (n * n); ((volatile u32 *)(fb_base + (u64)(y0 + y) * fb_pitch))[x0 + x] = 0xff000000 | v * 0x010101;
    }
    cx = 0; cy = top; __asm__ volatile("dsb sy"); con_on = 1;
}
static int quiet_said;
static void plot(u8 c) {
    if (c == '\r') cx = 0;
    else if (c == '\b') { if (cx) cx--; }
    else if (c == '\t') cx = (cx + 8) & ~7u;
    else if (c >= 32 && c < 127) { if (cx < cols) draw(cx, cy, c); cx++; }
    if (c == '\n' || cx >= cols) {
        cx = 0;
        if (++cy >= rows) {                                                  /* scroll a few lines at a time */
            u32 n = 8; cy = rows - n;
            for (u32 y = top; y < rows; y++) for (u32 x = 0; x < cols; x++) draw(x, y, y + n < rows ? cell[y + n][x] : ' ');
        }
    }
}

/* ---- the payload ----
 * The firmware loads one file at BUNDLE_PA. It holds the same image twice, because cheap USB sticks do lose blocks: every
 * chunk is compressed, has two CRCs, and is taken from whichever copy is intact.
 * u64 header: 0 magic, 1 parts, 2 build time, 3 chunks, 4 chunk table offset, 5 image size, 6 fixed regions,
 * 7 CRC of this page (with this field 0), 8 CRC of the chunk table; from 16 {address, size, first chunk} per part,
 * then {address, size} per region that nobody may modify. Chunk: u32 {offset / 16, bytes, CRC packed, CRC unpacked}. */
#define CHUNK 0x40000ULL
typedef struct { u32 off, len, crc, raw; } Chunk;
static u64 copyat[2], master; static int copies;      /* master: the copy whose header is good */
static u64 up4k(u64 v) { return (v + 4095) & ~4095ULL; }
static u32 crc32(u64 a, u64 len) {
    u32 c = ~0u;
    for (; len >= 8; len -= 8, a += 8) __asm__("crc32x %w0, %w0, %1" : "+r"(c) : "r"(*(u64 *)a));
    for (; len; len--, a++) __asm__("crc32b %w0, %w0, %w1" : "+r"(c) : "r"((u32)*(u8 *)a));
    return ~c;
}
static void drop_lines(u64 a, u64 len) { u64 e = a + len; for (a &= ~63ULL; a < e; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a)); __asm__ volatile("dsb sy"); }
static int header_ok(u64 at) {
    u64 *h = (u64 *)at; if (h[0] != BUNDLE_MAGIC) return 0;
    u64 *t = (u64 *)SCRATCH_PA; for (int i = 0; i < 512; i++) t[i] = h[i];
    t[7] = 0; if (crc32(SCRATCH_PA, 4096) != h[7]) return 0;
    return h[5] < 0x1b000000 && crc32(at + h[4], h[3] * sizeof(Chunk)) == h[8];
}
/* Both copies are the same bytes, so where they differ shows what kind of damage it is: holes, zeroes, foreign data. */
static void compare(u32 k) {
    Chunk *t = (Chunk *)(master + ((u64 *)master)[4]) + k; u64 a = copyat[0] + (u64)t->off * 16, b = copyat[1] + (u64)t->off * 16, first = ~0ULL, last = 0, n = 0;
    for (u64 i = 0; i + 8 <= t->len; i += 8) if (*(u64 *)(a + i) != *(u64 *)(b + i)) { if (!n++) first = i; last = i; }
    if (!n) return;
    LOG("[mon]   differs"); logkv("from", a + first); logkv("to", a + last + 8); logkv("words", n); LOG("\n");
    for (int c = 0; c < 2; c++) { LOG(c ? "[mon]   copy 1:" : "[mon]   copy 0:"); for (int i = 0; i < 3; i++) logkv("", *(u64 *)((c ? b : a) + first + 8 * i)); LOG("\n"); }
}
static u32 told;
/* Unpack chunk k to `to`; `quiet` for the second look after a panic. Returns 0 if no copy is usable. */
static u32 repaired;
static int unpack(u32 k, u64 to, u64 len, int quiet) {
    for (int c = 0; c < copies; c++) {
        Chunk *t = (Chunk *)(master + ((u64 *)master)[4]) + k; u64 src = copyat[c] + (u64)t->off * 16;
        const char *why = 0;
        if (crc32(src, t->len) != t->crc) why = "damaged on the USB stick/SD card";
        else for (int tries = 0; tries < 3; tries++) {
            if (inflate((u8 *)src, t->len, (u8 *)to, len) != len) { why = "does not unpack"; continue; }
            drop_lines(to, len);                                             /* check what the RAM holds, not the cache */
            if (crc32(to, len) == t->raw) { if (tries) { LOG("[mon] RAM ERROR, good after retry"); logkv("at", to); LOG("\n"); } if (c) repaired++; return 1; }
            why = "RAM ERROR: memory does not keep what is written";
        }
        if (!quiet && told++ < 24) { LOG("[mon] BAD chunk"); logkv("copy", c); logkv("n", k); logkv("at", src); logkv("to", to); LOG(" "); LOG(why); LOG("\n"); compare(k); }
    }
    return 0;
}
int board_unpack(void) {
    drop_lines(BUNDLE_PA, BUNDLE_END - BUNDLE_PA);
    for (u64 a = BUNDLE_PA; a < BUNDLE_END && !master; a += 0x100000) if (*(u64 *)a == BUNDLE_MAGIC) {
        if (header_ok(a)) master = a; else { LOG("[mon] damaged header"); logkv("at", a); LOG("\n"); }
    }
    if (!master) return 0;
    u64 *h = (u64 *)master; copyat[0] = BUNDLE_PA; copyat[1] = BUNDLE_PA + h[5]; copies = 2; build_epoch = h[2];
    LOG("[mon] payload"); logkv("header", master); logkv("chunks", h[3]); LOG("\n");
    u32 bad = 0; u64 t0 = RD(cntpct_el0);
    for (u64 n = 0; n < h[1]; n++) {
        u64 *p = h + 16 + 3 * n, size = up4k(p[1]);
        LOG("[mon] load"); logkv("to", p[0]); logkv("size", size); LOG("\n");
        for (u64 o = 0; o < size; o += CHUNK) bad += !unpack(p[2] + o / CHUNK, p[0] + o, size - o < CHUNK ? size - o : CHUNK, 0);
    }
    __asm__ volatile("dsb ish\nic ialluis\ndsb ish\nisb");
    LOG("[mon]"); logkv("seconds", (RD(cntpct_el0) - t0) / timer_hz); logkv("repaired", repaired); logkv("lost", bad); LOG("\n");
    if (bad) { LOG("[mon] macos15.bin did not arrive intact: copy it to the USB stick again, or use another stick.\n"); board_halt(); }
    LOG("[mon] payload ok, starting macOS\n");
    return 1;
}

/* ---- what went wrong ---- */
void board_status(void) {
    static const u32 t[] = {32, 0, 0x30046, 4, 0, 0, 0, 0}, r[] = {32, 0, 0x10002, 4, 0, 0, 0, 0};
    for (int k = 0; k < 2; k++) {
        for (u32 i = 0; i < 8; i++) mb[i] = (k ? t : r)[i];
        drop_lines((u64)mb, 64); int ok = mbox(); __asm__ volatile("dc ivac, %0\ndsb sy" ::"r"(mb));
        if (!ok) continue;
        if (!k) {
            logkv("board", mb[5]);
            u64 have = 256ULL << 20 << (mb[5] >> 20 & 7);                    /* new-style revision code: memory size */
            if (mb[5] >> 23 & 1 && GUEST_PA + GUEST_SIZE > have) {
                LOG("\n[mon] this build gives macOS more memory than this Pi has: build it with --ram-top 0x80000000\n"); board_halt();
            }
        }
        else { logkv("power", mb[5]); if (mb[5] & 0x10001) LOG(" UNDER-VOLTAGE: use a better power supply"); }
    }
    logkv("display", (u64)disp_w << 32 | disp_h); LOG("\n");
}
int board_xhci_firmware(void) {                                             /* VL805 at PCIe bus 1, device 0, function 0 */
    static const u32 r[] = {32, 0, 0x30058, 4, 4, 0x100000, 0, 0};
    for (u32 i = 0; i < 8; i++) mb[i] = r[i];
    drop_lines((u64)mb, 64); int ok = mbox(); drop_lines((u64)mb, 64); return ok;
}
/* After a panic: which of the data that nobody may change did change? */
void board_diagnose(void) {
    LOG("\n[mon] status"); board_status();
    if (copies) {
        u64 *h = (u64 *)master, *c = h + 16 + 3 * h[1]; u32 n = 0;
        for (u64 k = 0; k < h[6]; k++, c += 2)
            for (u64 i = 0; i < h[1]; i++) {
                u64 *p = h + 16 + 3 * i, size = up4k(p[1]); if (c[0] < p[0] || c[0] >= p[0] + size) continue;
                for (u64 o = 0; o < size; o += CHUNK) {
                    u64 len = size - o < CHUNK ? size - o : CHUNK, at = p[0] + o;
                    if (at + len <= c[0] || at >= c[0] + c[1] || !unpack(p[2] + o / CHUNK, SCRATCH_PA, len, 1)) continue;
                    for (u64 a = 0; a < len; a += 8) {
                        u64 got = *(u64 *)(at + a), want = *(u64 *)(SCRATCH_PA + a);
                        if (at + a < c[0] || at + a >= c[0] + c[1] || got == want || !got) continue;   /* XNU wipes the random seed */
                        if (n++ < 10) { LOG("[mon] CHANGED"); logkv("at", at + a); logkv("is", got); logkv("was", want); drop_lines(at + a, 8); logkv("ram", *(u64 *)(at + a)); LOG("\n"); }
                    }
                }
            }
        LOG("[mon] changed words:"); logkv("n", n); LOG("\n");
    }
}
/* The whole log, page after page, for whoever films the screen. Any new output goes back to the live view. */
#define LOGMAX 0x400000u
static u32 loglen, page; static u64 page_at, quiet_since; static int paging;
static void show_page(void) {
    const u8 *l = (u8 *)LOG_PA; u32 x = 0, y = top + 2, pages = 0; static u8 row[COLS];
    /* Count the pages, then draw the wanted one. */
    for (int pass = 0; pass < 2; pass++) {
        u32 pg = 0; x = 0; y = top + 2;
        if (pass) { if (page >= pages) page = 0; for (u32 r = top; r < top + 2; r++) for (u32 c = 0; c < cols; c++) draw(c, r, ' '); }
        for (u32 i = 0; i <= loglen; i++) {
            u8 c = i < loglen ? l[i] : '\n'; int nl = c == '\n';
            if (c >= 32 && c < 127) { row[x++] = c; nl = x >= cols; }
            if (!nl) continue;
            if (pass && pg == page) { for (u32 k = 0; k < cols; k++) draw(k, y, k < x ? row[k] : ' '); }
            x = 0; if (++y >= rows) { y = top + 2; pg++; }
        }
        if (!pass) pages = pg + (y > top + 2);
        else if (page == pages - 1) for (; y < rows; y++) for (u32 k = 0; k < cols; k++) draw(k, y, ' ');
    }
    static const char t[] = "=== malum-pi4 LOG: film this. Page "; u32 p = 0;
    for (; t[p]; p++) draw(p, top, t[p]);
    for (int k = 0; k < 2; k++) { u32 v = k ? pages : page + 1; draw(p++, top, '0' + v / 100 % 10); draw(p++, top, '0' + v / 10 % 10); draw(p++, top, '0' + v % 10); if (!k) draw(p++, top, '/'); }
    page++;
}
static void live(void) {                                                     /* redraw the end of the log */
    paging = 0; u32 i = loglen, n = 0; const u8 *l = (u8 *)LOG_PA;
    while (i && n < rows - top - 12) if (l[--i] == '\n') n++;
    for (u32 y = top; y < rows; y++) for (u32 x = 0; x < cols; x++) draw(x, y, ' ');
    cx = 0; cy = top; for (; i < loglen; i++) plot(l[i]);
}
void con_putc(u8 c) {
    while (__atomic_exchange_n(&con_lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
    quiet_since = RD(cntpct_el0); quiet_said = 0;
    if (con_on && loglen < LOGMAX && c != '\r') ((u8 *)LOG_PA)[loglen++] = c;
    if (con_on && !hidden) { if (paging) live(); else plot(c); }
    __atomic_store_n(&con_lock, 0, __ATOMIC_RELEASE);
}
/* Hand the screen to macOS, or take it back to show the end of the log. */
void con_show(int on) {
    if (!con_on || hidden == !on) return;
    hidden = !on; if (!on) return;
    for (u32 y = 0; y < fb_h; y++) for (u32 x = 0; x < fb_w; x++) ((volatile u32 *)(fb_base + (u64)y * fb_pitch))[x] = 0xff000000;
    for (u32 y = 0; y < ROWS; y++) for (u32 x = 0; x < COLS; x++) cell[y][x] = ' ';
    live();
}
static void pager(u64 hz) {
    u64 now = RD(cntpct_el0); if (!con_on || hidden) return;
    if (!paging) { paging = 1; page = 0; page_at = 0; }
    if (now - page_at > 4 * hz) { page_at = now; show_page(); }
}
/* Put the log on the USB stick. What this prints must not count as macOS making progress. */
static u32 saved, tries;
static void save(int final) {
    u64 q = quiet_since; int s = quiet_said; LOG("\n[mon] saving the log to LOG.TXT\n");
    io_lock(); int ok = usb_save((u8 *)LOG_PA, loglen); io_unlock();
    if (ok) { tries = 0; LOG(final ? "[mon] LOG SAVED. You can unplug the Pi and copy LOG.TXT from the USB stick.\n" : "[mon] log saved so far; macOS goes on, do not unplug yet\n"); saved = loglen; }
    else { tries++; saved = 0; }
    quiet_since = q; quiet_said = s;
}
#ifdef GPU_TEST                                                            /* for gpu/boot/el2.c */
void board_save_log(void) { save(0); }
#endif
u32 board_clock(u32 tag, u32 clock, u32 value) {                            /* a clock property: its answer, 0 without one (gpu/) */
    u32 r[] = {36, 0, tag, 12, 8, clock, value, 0, 0}; for (u32 i = 0; i < 9; i++) mb[i] = r[i];
    drop_lines((u64)mb, 64); int ok = mbox(); drop_lines((u64)mb, 64); return ok ? mb[6] : 0;
}
/* Called about once a second whatever XNU does. When nothing has been printed for a while, say where the CPU is. */
void board_tick(Frame *f) {
    u64 hz = timer_hz, idle = RD(cntpct_el0) - quiet_since; static u32 said;
    if (idle > 25 * hz && !quiet_said) {
        if (said++ < 20) { LOG("\n[mon] quiet for 25 s"); logkv("pc", f->elr); logkv("lr", f->x[30]); logkv("spsr", f->spsr); logkv("sp", RD(sp_el1)); logkv("tpidr", RD(tpidr_el1)); { extern u64 emul_count[4]; LOG("\n[mon] emulated"); logkv("user-atomics", emul_count[0]); logkv("user-crypto", emul_count[1]); logkv("kernel-atomics", emul_count[2]); logkv("kernel-crypto", emul_count[3]); extern u64 tramp_stats[3]; logkv("trampolines", tramp_stats[0]); logkv("pages", tramp_stats[1]); logkv("no-room", tramp_stats[2]); extern void emul_hot_report(void); emul_hot_report(); } vdisk_debug(); LOG("\n"); }
        quiet_said = 1; return;
    }
    /* Every 2 minutes: how much still traps, and where (the log on the stick says what to speed up next). */
    { static u64 rep, prof0; u64 t = RD(cntpct_el0); if (!rep) rep = prof0 = t;
      if (t - rep > 120 * hz) { rep = t; extern u64 emul_count[4]; extern void emul_hot_report(void);
        LOG("\n[mon] traps"); logkv("user-atomics", emul_count[0]); logkv("user-crypto", emul_count[1]); { extern u64 tramp_stats[3]; logkv("trampolines", tramp_stats[0]); logkv("no-room", tramp_stats[2]); } emul_hot_report(); prof_report(t - prof0); prof0 = t; { extern void ps_report(void); LOG("\n"); ps_report(); } LOG("\n"); } }
    /* macOS prints and never goes quiet, or it just did: keep the file on the stick current. */
    static u64 last; u64 now = RD(cntpct_el0); if (!last) last = now;
    if (tries < 3 && loglen > saved + 64 && (idle > 12 * hz || now - last > 60 * hz)) { save(quiet_said); last = RD(cntpct_el0); }
    if (quiet_said && saved != loglen && tries >= 3 && idle > 15 * hz) pager(hz);
}
void board_halt(void) {
    con_lock = 0; con_show(1); LOG("[mon] Stopped.\n");
    for (tries = 0; tries < 2;) { save(1); if (saved) for (;;) __asm__ volatile("wfe"); }
    LOG("[mon] The log is not on the stick. Photograph this screen; in 25 s the whole log follows, page by page: film it.\n");
    u64 hz = timer_hz, t = RD(cntpct_el0); while (RD(cntpct_el0) - t < 25 * hz) __asm__ volatile("yield");
    for (;;) pager(hz);
}
void board_watch(u8 c) {                                                     /* XNU's early panics end here, without a reset call */
    static const char end[] = "MACH Reboot", panic[] = "panic(cpu"; static u32 k, q;
    q = c == (u8)panic[q] ? q + 1 : c == (u8)panic[0];
    if (q == sizeof panic - 1) { q = 0; con_show(1); }
    static const char dump[] = "Denying core dump for pid"; static u32 d; extern void crash_report(void);
    d = c == (u8)dump[d] ? d + 1 : c == (u8)dump[0];
    if (d == sizeof dump - 1) { d = 0; crash_report(); }
    k = c == (u8)end[k] ? k + 1 : c == (u8)end[0];
    if (k == sizeof end - 1) { board_diagnose(); board_halt(); }
}
