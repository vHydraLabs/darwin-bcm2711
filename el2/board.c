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
void board_early(void) { uart_init(); fb_init(); }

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

/* The SD card payload: {magic, count, build time, {offset, address, size}...}, loaded by the firmware at BUNDLE_PA. */
int board_unpack(void) {
    u64 *h = (u64 *)BUNDLE_PA;
    for (u64 a = BUNDLE_PA; a < BUNDLE_PA + 4096; a += 64) __asm__ volatile("dc ivac, %0" ::"r"(a));
    DSB();
    if (h[0] != BUNDLE_MAGIC) return 0;
    build_epoch = h[2];
    for (u64 n = 0; n < h[1]; n++) {
        u64 s = BUNDLE_PA + h[3 + 3 * n], d = h[4 + 3 * n], len = (h[5 + 3 * n] + 63) & ~63ULL;
        LOG("[mon] load"); logkv("to", d); logkv("size", len); LOG("\n");
        for (u64 i = 0; i < len; i += 64) __asm__ volatile("dc ivac, %0" ::"r"(s + i));
        DSB();
        for (u64 i = 0; i < len; i += 64)
            __asm__ volatile("ldp x9, x10, [%0]\nldp x11, x12, [%0, #16]\nldp x13, x14, [%0, #32]\nldp x15, x16, [%0, #48]\n"
                "stp x9, x10, [%1]\nstp x11, x12, [%1, #16]\nstp x13, x14, [%1, #32]\nstp x15, x16, [%1, #48]\ndc cvau, %1"
                ::"r"(s + i), "r"(d + i) : "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "memory");
    }
    __asm__ volatile("dsb ish\nic ialluis\ndsb ish\nisb");
    return 1;
}
