/* pi-screen: a start-up screen of this project's own, drawn by the CPU while macOS has not drawn anything yet.
 *
 * It is NOT Apple's desktop and says so on the screen. It opens the display the way WindowServer does (IOMobileFramebuffer and
 * IOSurface), shows which programs macOS is starting, and steps aside as soon as WindowServer runs.
 * There is no Apple SDK here: the few declarations it needs are below, and stubs/ says which library has each function. */
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long u64;
#include "../el2/font.h"
typedef struct { double x, y, w, h; } Rect; typedef struct { double w, h; } Size;
typedef const void *Ref;
extern const u8 kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[];
extern const Ref kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat;
void *CFDictionaryCreateMutable(Ref, long, const void *, const void *); void CFDictionarySetValue(void *, Ref, Ref); Ref CFNumberCreate(Ref, long, const void *);
void *IOSurfaceCreate(Ref); int IOSurfaceLock(void *, u32, u32 *); int IOSurfaceUnlock(void *, u32, u32 *); void *IOSurfaceGetBaseAddress(void *); u64 IOSurfaceGetBytesPerRow(void *);
int IOMobileFramebufferGetMainDisplay(void **); int IOMobileFramebufferGetSecondaryDisplay(void **); int IOMobileFramebufferGetDisplaySize(void *, Size *); int IOMobileFramebufferSwapBegin(void *, int *);
int IOMobileFramebufferSwapSetLayer(void *, int, void *, Rect, Rect, int); int IOMobileFramebufferSwapEnd(void *); int IOMobileFramebufferRequestPowerChange(void *, int);
int dprintf(int, const char *, ...); int snprintf(char *, u64, const char *, ...); int sysctl(int *, u32, void *, u64 *, void *, u64); int sysctlbyname(const char *, void *, u64 *, void *, u64);
void *malloc(u64); void free(void *); int usleep(u32); u64 clock_gettime_nsec_np(int); int strcmp(const char *, const char *); void *memcpy(void *, const void *, u64); u64 strlen(const char *);

static u32 *px, W, H, row, k;                    /* the surface being drawn; k = size of a letter's dot */
static u32 *wall;
static void box(int x, int y, int w, int h, int r, u32 c, u32 a) {     /* rounded, with opacity a of 256 */
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        int dx = i < r ? r - i : i >= w - r ? i - (w - r - 1) : 0, dy = j < r ? r - j : j >= h - r ? j - (h - r - 1) : 0;
        if ((dx && dy && dx * dx + dy * dy > r * r) || (u32)(x + i) >= W || (u32)(y + j) >= H) continue;
        u32 *p = px + (u64)(y + j) * row + x + i, o = *p, q = 0;
        for (int s = 0; s < 24; s += 8) q |= (((o >> s & 255) * (256 - a) + (c >> s & 255) * a) >> 8) << s;
        *p = q | 0xff000000;
    }
}
static int text(int x, int y, u32 z, u32 c, const char *s) {
    for (; *s; s++, x += 8 * z) { const u8 *g = font[(u8)*s >= 32 && (u8)*s < 128 ? *s - 32 : 31];
        for (u32 j = 0; j < 8 * z; j++) for (u32 i = 0; i < 8 * z; i++) if (g[j / z] >> i / z & 1 && x + i < W && y + j < H) px[(u64)(y + j) * row + x + i] = c; }
    return x;
}
static u32 mix(u32 a, u32 b, u32 t) { u32 q = 0; for (int s = 0; s < 24; s += 8) q |= (((a >> s & 255) * (256 - t) + (b >> s & 255) * t) >> 8) << s; return q; }
static void wallpaper(void) {                    /* a dusk sky and three rows of hills: our own drawing */
    static const u32 sky[] = {0x141a3c, 0x4a2f6b, 0xb5486a, 0xf08a5a, 0xf8c37a}, hill[] = {0x5b3a68, 0x3a2b58, 0x1d1d40};
    for (u32 y = 0; y < H; y++) { u32 t = y * 1024 / H, i = t >> 8; for (u32 x = 0; x < W; x++) wall[y * W + x] = mix(sky[i], sky[i + 1], t & 255); }
    int cx = W * 7 / 10, cy = H * 11 / 20, r = H / 12;
    for (int y = -r; y <= r; y++) for (int x = -r; x <= r; x++) if (x * x + y * y <= r * r) wall[(cy + y) * W + cx + x] = 0xffe9b8;
    for (u32 n = 0; n < 3; n++) for (u32 x = 0; x < W; x++) {
        int h = 0; u32 len = W * 2 / (3 + 2 * n);                      /* two parabolic waves of different length */
        for (u32 m = 0; m < 2; m++) { u32 l = m ? len * 3 / 7 : len, p = (x + n * W / 5 + m * 97) % l; long d = p < l / 2 ? 1 : -1; long q = (long)(p % (l / 2) * 2048 / l) - 512; h += d * (long)(H / (m ? 40 : 18)) * (262144 - q * q) / 262144; }
        for (u32 y = H * (13 + 2 * n) / 20 - h; y < H; y++) wall[y * W + x] = hill[n];
    }
}
/* struct kinfo_proc of macOS on arm64 */
#define KP 648
#define KP_PID 40
#define KP_COMM 243
static u8 *procs; static u64 nprocs;
static void list(void) { int m[4] = {1, 14, 0, 0}; u64 n = 0; free(procs); procs = 0; nprocs = 0; if (sysctl(m, 3, 0, &n, 0, 0)) return; n += 32 * KP; procs = malloc(n); if (procs && !sysctl(m, 3, procs, &n, 0, 0)) nprocs = n / KP; }
static const char *name(u64 i) { return (const char *)procs + i * KP + KP_COMM; }
static int pid(u64 i) { return *(int *)(procs + i * KP + KP_PID); }
static int running(const char *s) { for (u64 i = 0; i < nprocs; i++) if (!strcmp(name(i), s)) return 1; return 0; }

static void frame(u32 tick) {
    char b[160], v[32] = "?", build[32] = "?"; u64 n = sizeof v, mem = 0; sysctlbyname("kern.osproductversion", v, &n, 0, 0); n = sizeof build; sysctlbyname("kern.osversion", build, &n, 0, 0); n = 8; sysctlbyname("hw.memsize", &mem, &n, 0, 0);
    u32 up = clock_gettime_nsec_np(8) / 1000000000, L = 12 * k, m = 16 * k;       /* L = a line, m = the margin */
    for (u32 y = 0; y < H; y++) memcpy(px + (u64)y * row, wall + (u64)y * W, W * 4);
    box(0, 0, W, 2 * L, 0, 0, 110); text(m, L - 4 * k, k, 0xffffffff, "darwin-bcm2711");
    snprintf(b, sizeof b, "%u:%02u", up / 60, up % 60); text(W - m - strlen(b) * 8 * k, L - 4 * k, k, 0xffffffff, b);
    int y = 4 * L; snprintf(b, sizeof b, "macOS %s", v); text(m, y, 3 * k, 0xffffffff, b); y += 4 * L;
    snprintf(b, sizeof b, "Raspberry Pi 4, %s, %lu MB", build, mem >> 20); text(m, y, k, 0xffffffff, b); y += 2 * L;
    int rows = ((int)H - y - 7 * (int)L) / (int)L, w = W - 2 * m; if (rows < 1) return;
    if (rows > 24) rows = 24;
    box(m, y, w, (rows + 3) * L, 8 * k, 0x101020, 150);
    snprintf(b, sizeof b, "Programas en marcha: %lu  %c", nprocs, "|/-\\"[tick & 3]); text(m + L, y + L - 4 * k, k, 0xffffd890, b); y += 2 * L;
    /* the newest come first; as many columns as fit */
    u32 col = 26 * 8 * k, cols = (w - 2 * L) / col, shown = 0; if (!cols) cols = 1;
    int last = 1 << 30;
    for (; shown < cols * rows; shown++) {
        int best = -1; u64 at = 0; for (u64 i = 0; i < nprocs; i++) if (pid(i) < last && pid(i) > best) best = pid(i), at = i;
        if (best < 0) break;
        last = best; snprintf(b, sizeof b, "%5d %.16s", best, name(at)); text(m + L + shown / rows * col, y + shown % rows * L, k, 0xffffffff, b);
    }
    box(0, H - 2 * L, W, 2 * L, 0, 0, 110); text(m, H - L - 4 * k, k, 0xffffffff, "Pantalla de arranque de darwin-bcm2711. No es el escritorio de Apple.");
}
int main(void) {
    void *fb = 0, *s[2]; Size z = {0, 0}; int r = -1;
    /* the main one is built in; HDMI counts as external */
    for (int i = 0; i < 60 && (r = IOMobileFramebufferGetMainDisplay(&fb)) && (r = IOMobileFramebufferGetSecondaryDisplay(&fb)); i++) { if (!i) dprintf(2, "pi-screen: waiting for a display: %x\n", r); usleep(1000000); }
    if (r || !fb) { dprintf(2, "pi-screen: no display: %x\n", r); return 1; }
    r = IOMobileFramebufferGetDisplaySize(fb, &z); W = z.w; H = z.h; dprintf(2, "pi-screen: display %ux%u (%x)\n", W, H, r); if (!W || !H) return 1;
    k = W / 960 ? W / 960 : 1; wall = malloc((u64)W * H * 4); if (!wall) return 1;
    wallpaper();
    u32 v[4] = {W, H, 4, 'BGRA'}; Ref key[4] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat};
    void *d = CFDictionaryCreateMutable(0, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    for (int i = 0; i < 4; i++) CFDictionarySetValue(d, key[i], CFNumberCreate(0, 3, &v[i]));
    for (int i = 0; i < 2; i++) if (!(s[i] = IOSurfaceCreate(d))) { dprintf(2, "pi-screen: no memory for the picture\n"); return 1; }
    IOMobileFramebufferRequestPowerChange(fb, 1);
    for (u32 t = 0;; t++) {
        list(); if (running("WindowServer")) { usleep(2000000); continue; }                        /* its turn; ours again if it dies */
        void *b = s[t & 1]; int id = 0; IOSurfaceLock(b, 0, 0); px = IOSurfaceGetBaseAddress(b); row = IOSurfaceGetBytesPerRow(b) / 4; frame(t); IOSurfaceUnlock(b, 0, 0);
        Rect all = {0, 0, W, H}; int e[3]; e[0] = IOMobileFramebufferSwapBegin(fb, &id); e[1] = IOMobileFramebufferSwapSetLayer(fb, 0, b, all, all, 0); e[2] = IOMobileFramebufferSwapEnd(fb);
        if (t < 2 || e[0] || e[1] || e[2]) dprintf(2, "pi-screen: picture %u, swap %d: %x %x %x\n", t, id, e[0], e[1], e[2]);
        usleep(1000000);
    }
}
