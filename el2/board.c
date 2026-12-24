/* What the Pi's firmware leaves to us: serial pins and clock, a framebuffer with a text console, and
 * unpacking the SD card payload. board_early() runs with the MMU off, so its mailbox buffer is uncached. */
#include "mon.h"
#include "font.h"
#define GPIO 0xfe200000ULL
#define MBOX 0xfe00b880ULL
#define UART 0xfe201000ULL
#define COLS 256
#define ROWS 80
u64 fb_base, fb_size, build_epoch = 1766600000; static u32 fb_w, fb_h, fb_pitch, cols, rows, cx, cy, con_lock;
u32 con_on; static u8 cell[ROWS][COLS];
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
    if (w < 640 || h < 480 || w > 2048 || h > 1280) { w = 1280; h = 720; }
    u32 req[] = {120, 0, 0x48003, 8, 0, w, h, 0x48004, 8, 0, w, h, 0x48005, 4, 0, 32, 0x48006, 4, 0, 0,
                 0x40001, 8, 0, 4096, 0, 0x40008, 4, 0, 0, 0};
    for (u32 i = 0; i < 30; i++) mb[i] = req[i];
    if (!mbox() || !mb[23] || mb[15] != 32) return;
    fb_w = mb[5]; fb_h = mb[6]; fb_pitch = mb[28]; fb_base = mb[23] & 0x3fffffff; fb_size = mb[24];
    if (!fb_pitch) fb_pitch = fb_w * 4;
    cols = fb_w / 8 < COLS ? fb_w / 8 : COLS; rows = fb_h / 16 < ROWS ? fb_h / 16 : ROWS;
}
/* The firmware may have booted from USB: put PCIe, and with it the USB controller, back in reset so that it cannot write
 * to memory any more (BRCM STB RGR1_SW_INIT_1: bridge reset, PERST#). */
static void pcie_off(void) {
    probing = 1; ISB();
    u32 v = MMIO(0xfd509210); __asm__ volatile("dsb sy\nisb");
    if (probing == 1) { MMIO(0xfd509210) = v | 3; __asm__ volatile("dsb sy\nisb"); }
    probing = 0;
}
void board_early(void) { uart_init(); fb_init(); pcie_off(); }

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
    cx = cy = 0; __asm__ volatile("dsb sy"); con_on = 1;
}
void con_putc(u8 c) {
    if (!con_on) return;
    while (__atomic_exchange_n(&con_lock, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
    if (c == '\r') cx = 0;
    else if (c == '\b') { if (cx) cx--; }
    else if (c == '\t') cx = (cx + 8) & ~7u;
    else if (c >= 32 && c < 127) { if (cx < cols) draw(cx, cy, c); cx++; }
    if (c == '\n' || cx >= cols) {
        cx = 0;
        if (++cy >= rows) {                                                  /* scroll a few lines at a time */
            u32 n = 8; cy = rows - n;
            for (u32 y = 0; y < rows; y++) for (u32 x = 0; x < cols; x++) draw(x, y, y + n < rows ? cell[y + n][x] : ' ');
        }
    }
    __atomic_store_n(&con_lock, 0, __ATOMIC_RELEASE);
}

/* The payload, loaded by the firmware at BUNDLE_PA: u64 {magic, count, build time, offset of the CRC table, checks},
 * {offset, address, size} per part from h[8], then {offset, address, size} for regions that must never change.
 * There is one CRC-32 per 4 KiB of every part, so damage on the way here is found before XNU trips over it. */
static u64 up4k(u64 v) { return (v + 4095) & ~4095ULL; }
static u64 *hdr(void) { return (u64 *)BUNDLE_PA; }
static u32 crc4k(u64 a) {
    u32 c = ~0u; u64 *p = (u64 *)a;
    for (int i = 0; i < 512; i++) __asm__("crc32x %w0, %w0, %1" : "+r"(c) : "r"(p[i]));
    return ~c;
}
static void drop_lines(u64 a, u64 len) { for (u64 e = a + len; a < e; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a)); __asm__ volatile("dsb sy"); }
static u32 verify(int copy) {
    u64 *h = hdr(); u32 *crc = (u32 *)(BUNDLE_PA + h[3]), bad = 0;
    for (u64 n = 0; n < h[1]; n++) {
        u64 *p = h + 8 + 3 * n, a = copy ? p[1] : BUNDLE_PA + p[0];
        for (u64 o = 0; o < p[2]; o += 4096) {
            u32 want = *crc++;
            if (crc4k(a + o) == want) continue;
            if (bad++ < 6) { LOG(copy ? "[mon] BAD COPY" : "[mon] BAD DATA"); logkv("part", n); logkv("offset", o); logkv("at", a + o); drop_lines(a + o, 4096); LOG(crc4k(a + o) == want ? " (good on second read)\n" : "\n"); }
        }
    }
    return bad;
}
void board_status(void) {
    static const u32 t[] = {32, 0, 0x30046, 4, 0, 0, 0, 0}, r[] = {32, 0, 0x10002, 4, 0, 0, 0, 0};
    for (int k = 0; k < 2; k++) {
        for (u32 i = 0; i < 8; i++) mb[i] = (k ? t : r)[i];
        drop_lines((u64)mb, 64); int ok = mbox(); __asm__ volatile("dc ivac, %0\ndsb sy" ::"r"(mb));
        if (!ok) continue;
        if (!k) logkv("board", mb[5]);
        else { logkv("power", mb[5]); if (mb[5] & 0x10001) LOG(" UNDER-VOLTAGE: use a better power supply"); }
    }
    LOG("\n");
}
static int same_or_zero(u64 a, u64 b) { return a == b || !a; }             /* XNU wipes the random seed */
/* After a panic: which of the data that nobody may change did change? */
void board_diagnose(void) {
    u64 *h = hdr(), *c = h + 8 + 3 * h[1]; u32 n = 0;
    LOG("\n[mon] status"); board_status();
    if (h[0] != BUNDLE_MAGIC) return;
    for (u64 k = 0; k < h[4]; k++, c += 3)
        for (u64 o = 0; o < c[2]; o += 8) {
            u64 want = *(u64 *)(BUNDLE_PA + c[0] + o), got = *(u64 *)(c[1] + o);
            if (same_or_zero(got, want)) continue;
            if (n++ < 10) { LOG("[mon] CHANGED"); logkv("at", c[1] + o); logkv("is", got); logkv("was", want); drop_lines((c[1] + o) & ~63ULL, 64); logkv("ram", *(u64 *)(c[1] + o)); LOG("\n"); }
        }
    LOG("[mon] changed words:"); logkv("n", n); logkv("bad source blocks", verify(0));
    LOG("\n[mon] Stopped. Take a photo of the whole screen, then unplug the Pi.\n");
}
void board_watch(u8 c) {                                                     /* XNU's early panics end here, without a reset call */
    static const char end[] = "MACH Reboot"; static u32 k;
    k = c == (u8)end[k] ? k + 1 : c == (u8)end[0];
    if (k == sizeof end - 1) { board_diagnose(); for (;;) __asm__ volatile("wfi"); }
}
int board_unpack(void) {
    u64 *h = hdr();
    for (u64 a = BUNDLE_PA; a < BUNDLE_PA + 4096; a += 64) __asm__ volatile("dc ivac, %0" ::"r"(a));
    DSB();
    if (h[0] != BUNDLE_MAGIC) return 0;
    build_epoch = h[2];
    u64 end = BUNDLE_PA + h[5];
    for (u64 a = BUNDLE_PA; a < end; a += 64) __asm__ volatile("dc ivac, %0" ::"r"(a));
    DSB();
    LOG("[mon] checking the payload\n");
    u32 bad = verify(0);
    if (bad) {
        LOG("[mon]"); logkv("damaged blocks", bad); LOG("\n[mon] macos15.bin did not arrive intact: copy it to the USB stick again, or use another stick.\n[mon] Stopped. Take a photo of the screen.\n");
        for (;;) __asm__ volatile("wfi");
    }
    for (u64 n = 0; n < h[1]; n++) {
        u64 *p = h + 8 + 3 * n, s = BUNDLE_PA + p[0], d = p[1], len = (p[2] + 63) & ~63ULL;
        LOG("[mon] load"); logkv("to", d); logkv("size", len); LOG("\n");
        for (u64 i = 0; i < len; i += 64)
            __asm__ volatile("ldp x9, x10, [%0]\nldp x11, x12, [%0, #16]\nldp x13, x14, [%0, #32]\nldp x15, x16, [%0, #48]\n"
                "stp x9, x10, [%1]\nstp x11, x12, [%1, #16]\nstp x13, x14, [%1, #32]\nstp x15, x16, [%1, #48]"
                ::"r"(s + i), "r"(d + i) : "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "memory");
        if (p[2] & 4095) for (u64 i = len; i & 4095; i += 8) *(u64 *)(d + i) = 0;
        DSB(); drop_lines(d, up4k(len));                                      /* to RAM: checked and used as RAM really holds it */
    }
    __asm__ volatile("dsb ish\nic ialluis\ndsb ish\nisb");
    bad = verify(1); if (bad) { LOG("[mon]"); logkv("bad copies", bad); LOG("\n"); }
    LOG("[mon] payload ok, starting macOS\n");
    return 1;
}
