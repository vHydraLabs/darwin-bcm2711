/* A keyboard and a mouse for macOS: two virtio input devices (vdisk.c) fed by the USB keyboards and mice (usb.c).
 * Apple's AppleVirtIOInput tells them apart by their event bits: relative X and Y make a mouse, keys without BTN_LEFT a
 * keyboard. Its keyboard turns Linux key codes back into a boot-protocol report; the mouse makes buttons, X, Y and the
 * wheel into a 4-byte report. Events wait here until the driver offers buffers; mouse motion adds up meanwhile. */
#include "mon.h"
#include "virtio.h"
enum { EV_SYN, EV_KEY, EV_REL };
/* HID keyboard usage -> Linux key code (0: none) */
static const u8 code_of[0x86] = {
    [0x04] = 30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44,   /* a..z */
    [0x1e] = 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,                                                                                 /* 1..0 */
    [0x28] = 28, 1, 14, 15, 57, 12, 13, 26, 27, 43, 43, 39, 40, 41, 51, 52, 53, 58,                    /* return .. caps lock */
    [0x3a] = 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 87, 88,                                                           /* F1..F12 */
    [0x46] = 99, 70, 119, 110, 102, 104, 111, 107, 109, 106, 105, 108, 103,                  /* print screen .. arrows */
    [0x53] = 69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71, 72, 73, 82, 83,                                       /* keypad */
    [0x64] = 86, 127, 116, 117, 183, 184, 185, 186, 187, 188, 189, 190, 191, 192, 193, 194,      /* ISO key .. F13..F24 */
    [0x7f] = 113, 115, 114, [0x85] = 121,                                                       /* mute, volume, keypad comma */
};
static const u8 modifier[8] = {29, 42, 56, 125, 97, 54, 100, 126};           /* left ctrl, shift, alt, gui, then the right ones */
static const u16 button[3] = {0x110, 0x112, 0x111};          /* Apple's driver puts BTN_MIDDLE on button 2, the secondary click */

static struct { u8 sel, sub; u16 seen; u32 again; } st[NVDEV];
static u16 keys[64]; static u32 khead, ktail;                               /* key changes macOS has not had: code | down << 15 */
static s32 mdx, mdy, mwheel; static u8 mbtn, msent;
static u64 nkeys, nmoves, lost, leds, nsent, nirq; static int flushed;

static void give(Vq *q, u16 type, u16 code, s32 value) {
    u64 a; u32 len, fl, head = vq_next(q, &a, &len, &fl), ev[2] = {type | (u32)code << 16, (u32)value};
    if (head == ~0u) return;
    if (a && len >= 8 && fl & 2 && !(fl & 4)) { for (u32 i = 0; i < 8; i++) ((volatile u8 *)a)[i] = ((u8 *)ev)[i]; vq_used(q, head, 8); }
    else vq_used(q, head, 0);
}
static void flush_keyboard(void) {
    Vq *q = vq_get(VD_KEYBOARD, 0); int any = 0; if (!q) { khead = ktail; return; }
    while (khead != ktail && vq_waiting(q) >= 2) { u16 k = keys[khead++ % 64]; give(q, EV_KEY, k & 0x7fff, k >> 15); give(q, EV_SYN, 0, 0); any = 1; }
    if (any) vq_interrupt(VD_KEYBOARD, q);
}
static s32 part(s32 *v) { s32 p = *v > 127 ? 127 : *v < -127 ? -127 : *v; *v -= p; return p; }  /* a report holds one byte */
static void flush_mouse(void) {
    Vq *q = vq_get(VD_MOUSE, 0); int any = 0; if (!q) { mdx = mdy = mwheel = 0; msent = mbtn; return; }
    for (;;) {
        u32 ch = mbtn ^ msent, need = __builtin_popcount(ch) + !!mdx + !!mdy + !!mwheel;
        if (!need || vq_waiting(q) < need + 1) break;
        for (u32 b = 0; b < 3; b++) if (ch >> b & 1) give(q, EV_KEY, button[b], mbtn >> b & 1);
        if (mdx) give(q, EV_REL, 0, part(&mdx));
        if (mdy) give(q, EV_REL, 1, part(&mdy));
        if (mwheel) give(q, EV_REL, 8, part(&mwheel));
        give(q, EV_SYN, 0, 0); msent = mbtn; any = 1; nsent++;
    }
    if (any) { vq_interrupt(VD_MOUSE, q); nirq++; }
}
static void key(u32 code, u32 down) {
    if (!code || !vq_get(VD_KEYBOARD, 0)) return;
    if (ktail - khead >= 64) { lost++; return; }
    keys[ktail++ % 64] = code | down << 15; nkeys++;
}
/* A boot-protocol keyboard report; prev: the device's previous one. */
void vinput_keyboard(u8 *prev, const u8 *r, u32 n) {
    u8 cur[8]; for (u32 i = 0; i < 8; i++) cur[i] = i < n ? r[i] : 0;
    if (cur[2] == 1) return;                                                 /* too many keys at once: wait for a clear report */
    for (u32 b = 0; b < 8; b++) if ((cur[0] ^ prev[0]) >> b & 1) key(modifier[b], cur[0] >> b & 1);
    for (int down = 0; down < 2; down++) {
        const u8 *a = down ? cur : prev, *b = down ? prev : cur;
        for (u32 i = 2; i < 8; i++) {
            u32 u = a[i], j = 2; if (u < 4) continue;
            while (j < 8 && b[j] != u) j++;
            if (j == 8) key(u < sizeof code_of ? code_of[u] : 0, down);
        }
    }
    for (u32 i = 0; i < 8; i++) prev[i] = cur[i];
    flush_keyboard();
}
/* A boot-protocol mouse report: buttons, X, Y and, on most mice, the wheel. */
void vinput_mouse(const u8 *r, u32 n) {
    if (n < 3) return;
    mbtn = r[0] & 7; mdx += (s8)r[1]; mdy += (s8)r[2];
    if (n > 3) mwheel -= (s8)r[3];                                           /* the driver negates it again */
    if (mdx > 30000 || mdx < -30000) mdx = mdx > 0 ? 30000 : -30000;
    if (mdy > 30000 || mdy < -30000) mdy = mdy > 0 ? 30000 : -30000;
    if (mwheel > 1000 || mwheel < -1000) mwheel = 0;
    nmoves++;
    /* At most one delivery per USB poll (about 100 a second): a gaming mouse reports 1000 times a second, and an interrupt
       for each kept macOS's HID driver too busy to move the pointer. The motion of the rest waits for the next report. */
    if (!flushed) { flushed = 1; flush_mouse(); }
}
void vinput_poll_start(void) { flushed = 0; }

/* Device configuration: the driver writes a selector and a sub-selector, then reads a size and the data. */
u64 vinput_config(u32 k, u32 o, int wr, u32 n, u64 v) {
    if (wr) { for (u32 i = 0; i < n; i++) { if (o + i == 0) st[k].sel = v >> 8 * i; if (o + i == 1) st[k].sub = v >> 8 * i; } return 0; }
    static u8 c[136]; u8 *d = c + 8; u32 size = 0, mouse = k == VD_MOUSE;
    for (u32 i = 0; i < sizeof c; i++) c[i] = 0;
    c[0] = st[k].sel; c[1] = st[k].sub;
    switch (st[k].sel) {
    case 1: case 2: { const char *s = st[k].sel == 2 ? (mouse ? "malum-pi4-mouse" : "malum-pi4-keyboard") : mouse ? "USB mouse" : "USB keyboard"; while (s[size]) { d[size] = s[size]; size++; } break; }
    case 3: d[0] = 3; d[2] = 0xf4; d[3] = 0x1a; d[4] = mouse ? 2 : 1; d[6] = 1; size = 8; break;               /* USB, vendor, product, version */
    case 0x11:
        if (st[k].sub == EV_SYN) { d[0] = mouse ? 7 : 3; size = 1; }
        else if (st[k].sub == EV_KEY && mouse) { d[0x110 / 8] = 7; size = 0x110 / 8 + 1; }
        else if (st[k].sub == EV_KEY) { for (u32 u = 0; u < sizeof code_of; u++) d[code_of[u] / 8] |= 1 << code_of[u] % 8; for (u32 b = 0; b < 8; b++) d[modifier[b] / 8] |= 1 << modifier[b] % 8; d[0] &= ~1; size = 194 / 8 + 1; }
        else if (st[k].sub == EV_REL && mouse) { d[0] = 3; d[1] = 1; size = 2; }                                    /* X, Y, wheel */
        break;
    }
    c[2] = size; u64 r = 0;
    for (u32 i = 0; i < n && o + i < sizeof c; i++) r |= (u64)c[o + i] << 8 * i;
    return r;
}
void vinput_notify(u32 k, u32 qn) {
    if (qn == 0) { if (k == VD_KEYBOARD) flush_keyboard(); else flush_mouse(); return; }
    Vq *q = vq_get(k, 1); if (!q) return;
    u64 a; u32 len, fl, head, any = 0;
    while ((head = vq_next(q, &a, &len, &fl)) != ~0u) {                      /* status: the keyboard's lights */
        if (a && len >= 8 && *(volatile u16 *)a == 0x11 && *(volatile u16 *)(a + 2) < 3) {
            u32 bit = 1u << *(volatile u16 *)(a + 2); leds = *(volatile u32 *)(a + 4) ? leds | bit : leds & ~bit;
            usb_leds(leds);
        }
        vq_used(q, head, 0); any = 1;
    }
    if (any) vq_interrupt(k, q);
}
void vinput_reset(u32 k) { st[k].sel = st[k].sub = 0; st[k].again = 0; if (k == VD_KEYBOARD) khead = ktail; else { mdx = mdy = mwheel = 0; msent = mbtn; } }
/* Every second: what waited for buffers, and the interrupt again if the driver has taken nothing back for a second
 * (the same lost message as the disk's). */
void vinput_tick(void) {
    for (u32 k = VD_KEYBOARD; k <= VD_MOUSE; k++) {
        if (k == VD_KEYBOARD) flush_keyboard(); else flush_mouse();
        Vq *q = vq_get(k, 0); if (!q) continue;
        u16 av = ((volatile u16 *)q->avail)[1];
        if (av != st[k].seen || vq_waiting(q)) { st[k].seen = av; st[k].again = 0; }
        else if (q->last && st[k].again < 3) { st[k].again++; vq_interrupt(k, q); }
    }
}
void vinput_debug(void) { LOG("\n[mon] input"); logkv("keys", nkeys); logkv("moves", nmoves); logkv("mouse-sent", nsent); logkv("mouse-irq", nirq); logkv("waiting-x", (u64)(s64)mdx); logkv("waiting-y", (u64)(s64)mdy); { Vq *q = vq_get(VD_MOUSE, 0); logkv("mouse-buffers", q ? vq_waiting(q) : 0); } logkv("lost", lost); logkv("kbd-queue", vq_get(VD_KEYBOARD, 0) != 0); logkv("mouse-queue", vq_get(VD_MOUSE, 0) != 0); usb_hid_debug(); }
