/* The Pi's HDMI framebuffer as a macOS display, drawn by the CPU.
 *
 * WindowServer on arm64 only opens IOMobileFramebuffer devices. The kernelcache already holds a complete one for virtual
 * machines, AppleParavirtDisplay, whose hardware is an Apple host. dsp_gpu_start() creates that object without its GPU, and
 * the functions below replace the few that talk to the host. The swap queue, the user client and the properties stay Apple's.
 * Offsets are those of the 15.6.1 (24G90) VMA2 kernelcache. This blob has no writable data: state lives in a State.
 * The caller of every function but dsp_gpu_start() holds the display's command gate. */
#pragma GCC optimize("no-tree-loop-distribute-patterns")
#pragma GCC diagnostic ignored "-Wmultichar"
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long u64; typedef int s32; typedef signed long s64;
#define FLD(p, o, t) (*(volatile t *)((u8 *)(p) + (o)))
#define PTR(p, o) ((void *)FLD(p, o, u64))
#define VT(p, slot) ((*(void ***)(p))[slot])
#define CALL(r, f, ...) ((r (*)(__VA_ARGS__))(f))
/* kernel functions */
#define IOMallocZeroData CALL(void *, 0xfffffe00084e8b60, u64)
#define IOMallocZero CALL(void *, 0xfffffe00084e790c, u64)
#define withPhysicalAddress CALL(void *, 0xfffffe0008573e20, u64, u64, u32)
#define lockSeed CALL(u32, 0xfffffe0009ab2c34, void *)
#define createDisplayAttributes CALL(void, 0xfffffe0008cd0860, void *)
#define newDisplay() CALL(void *, 0xfffffe0008cceb58, void *)((void *)0xfffffe000a88fd60)
#define initDisplay CALL(u32, 0xfffffe0008ccf064, void *, void *, u32)
#define IOLockAlloc CALL(void *, 0xfffffe00084e9568, void)
#define IOLockLock CALL(void, 0xfffffe0007dea76c, void *)
#define IOLockUnlock CALL(void, 0xfffffe0007debd80, void *)
#define thread_call_allocate_with_priority CALL(void *, 0xfffffe0007e37150, void (*)(void *, void *), void *, u32)
#define thread_call_enter CALL(u32, 0xfffffe0007e3781c, void *)
/* virtual functions */
#define release(o) CALL(void, VT(o, 5), void *)(o)
#define setString(o, k, v) CALL(int, VT(o, 82), void *, const char *, const char *)(o, k, v)
#define setBool(o, k, v) CALL(int, VT(o, 83), void *, const char *, u32)(o, k, v)
#define mapMemory(md, opt) CALL(void *, VT(md, 69), void *, u32)(md, opt)
#define mapAddress(m) CALL(u8 *, VT(m, 39), void *)(m)
/* AppleParavirtDisplay, AppleParavirtGPU and IOSurface */
#define D_GPU 7024
#define D_SHARED 7112
#define G_REGS 992
#define SURFACE_MD(s) PTR(s, 48)
#define SURFACE_W(s) ((u32)FLD(s, 88, u64))
#define SURFACE_H(s) ((u32)FLD(s, 96, u64))
#define SURFACE_ROW(s) FLD(s, 104, u64)
#define SURFACE_OFFSET(s) FLD(s, 120, u64)
#define SURFACE_FORMAT(s) FLD(s, 128, u32)
#define CUR 256
#define MAPS 6
typedef struct {
    u8 regs[0x1000], task[0x400], shared[0x1000];           /* what the Apple host would provide */
    void *chan, *chan_vt[64];
    u8 *fb; u32 w, h, pitch, frames, on, busy;
    u32 *base, *cursor;                                     /* the last frame without the cursor; the cursor's pixels */
    void *cur_surface; u32 cur_seed, cur_w, cur_h, cur_on; s32 cur_x, cur_y;
    struct { void *md; u8 *va; u32 used; } map[MAPS]; u32 clock; void *maps[MAPS];
    u32 changed, ticks, frames0, changed_all;               /* for the log: what reached the screen */
    u32 real, real0; u64 swap_t, swap_max;                  /* frames that changed a pixel; time spent copying them */
    u32 sec0, best;                                         /* real frames at the start of this second; most in one second this minute */
    /* The copy of a frame runs in a thread call, not in WindowServer's call: WindowServer draws the next frame meanwhile.
     * lock: held while the copy or the cursor touch the screen; copying: a copy is queued or running. */
    void *lock, *call; u32 copying; const u8 *p_src; u32 p_w, p_h, p_fmt; u64 p_row;
} State;
/* Apple's variadic functions take their variable arguments on the stack only: fill the registers first. */
static void say(const char *f, u64 a, u64 b, u64 c, u64 d, u64 e) {
    CALL(void, 0xfffffe00084e8ec0, const char *, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64)(f, 0, 0, 0, 0, 0, 0, 0, a, b, c, d, e);
}
static inline State *state(void *d) { return PTR(PTR(d, D_GPU), G_REGS); }

static u64 monitor(u64 op, u64 *b, u64 *c) {                /* el2/main.c: 0 describes the framebuffer, 1 takes it over */
    register u64 x0 __asm__("x0") = op; register u64 x1 __asm__("x1"); register u64 x2 __asm__("x2");
    __asm__ volatile("hvc #0x801" : "+r"(x0), "=r"(x1), "=r"(x2) :: "memory");
    if (b) *b = x1;
    if (c) *c = x2;
    return x0;
}
static const char *chan_name(void *c) { (void)c; return "PiDisplay"; }

/* A kernel mapping of a surface's memory. WindowServer swaps between a few surfaces: keep those mapped. */
/* WindowServer and the kernel may write a surface through a mapping that skips the data cache (write-combining), while
 * ours reads through the cache: on the Pi the cache then hands back old bytes, 64 at a time (16 pixels), which showed as
 * coloured dashes all over the screen. QEMU has no caches, so it never showed there. Drop our cached copy first. */
static void uncached(const u8 *p, u64 n) {
    for (u64 a = (u64)p & ~63UL, e = (u64)p + n; a < e; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
}

static u8 *surface_pixels(State *s, void *surf) {
    void *md = SURFACE_MD(surf); u32 k = 0;
    if (!md) return 0;
    for (u32 i = 0; i < MAPS; i++) {
        if (s->map[i].md == md) { s->map[i].used = ++s->clock; return s->map[i].va + SURFACE_OFFSET(surf); }
        if (s->map[i].used < s->map[k].used) k = i;
    }
    void *m = mapMemory(md, 0x1000); if (!m) return 0;      /* read-only; the map holds a reference to the memory */
    if (s->maps[k]) release(s->maps[k]);
    s->maps[k] = m; s->map[k].md = md; s->map[k].va = mapAddress(m); s->map[k].used = ++s->clock;
    return s->map[k].va + SURFACE_OFFSET(surf);
}

static u32 half8(u32 h) {                                   /* half float, 0..1 -> 0..255 */
    u32 e = h >> 10 & 31, m = (h & 1023) | 1024;
    if (h >> 15 || e < 5) return 0;
    return e >= 15 ? 255 : (m * 255 + (1u << (24 - e))) >> (25 - e);
}
/* One row of pixels as BGRA. Returns 0 for a format this cannot show. */
static int convert(u32 *out, const u8 *in, u32 n, u32 fmt) {
    if (fmt == 'RGhA') { const u16 *p = (const u16 *)in; for (u32 i = 0; i < n; i++, p += 4) out[i] = half8(p[0]) << 16 | half8(p[1]) << 8 | half8(p[2]) | 0xff000000; }
    else if (fmt == 'l10r' || fmt == 'w30r' || fmt == 'R10k') { const u32 *p = (const u32 *)in; for (u32 i = 0; i < n; i++) out[i] = (p[i] >> 22 & 255) << 16 | (p[i] >> 12 & 255) << 8 | (p[i] >> 2 & 255) | 0xff000000; }
    else return 0;
    return 1;
}

static u32 over(u32 dst, u32 src) {                         /* src is premultiplied */
    u32 k = 256 - (src >> 24) - (src >> 31), rb = (dst & 0xff00ff) * k >> 8 & 0xff00ff, g = (dst >> 8 & 0xff) * k & 0xff00;
    return src + (rb | g);
}
/* Bring a rectangle of the screen up to date: last frame plus cursor. */
static void compose(State *s, s32 x0, s32 y0, s32 x1, s32 y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (s32)s->w) x1 = s->w;
    if (y1 > (s32)s->h) y1 = s->h;
    for (s32 y = y0; y < y1; y++) {
        const u32 *b = s->base + (u64)y * s->w; volatile u32 *o = (volatile u32 *)(s->fb + (u64)y * s->pitch); s32 cy = y - s->cur_y;
        int in = s->cur_on && cy >= 0 && cy < (s32)s->cur_h;
        for (s32 x = x0; x < x1; x++) {
            u32 v = b[x]; s32 cx = x - s->cur_x;
            if (in && cx >= 0 && cx < (s32)s->cur_w) v = over(v, s->cursor[cy * CUR + cx]);
            o[x] = v;
        }
    }
}
static void compose_cursor(State *s) { if (s->cur_on) compose(s, s->cur_x, s->cur_y, s->cur_x + (s32)s->cur_w, s->cur_y + (s32)s->cur_h); }

static void take_screen(State *s) {
    if (s->on) return;
    s->on = 1; monitor(1, 0, 0);
    for (u32 y = 0; y < s->h; y++) for (u32 x = 0; x < s->w; x++) ((volatile u32 *)(s->fb + (u64)y * s->pitch))[x] = s->base[(u64)y * s->w + x] = 0xff000000;
}

/* The copy itself: what changed since the last frame goes to the screen, the cursor on top. Runs with s->lock held. */
static void copy_frame(State *s) {
    const u8 *src = s->p_src; u32 w = s->p_w, h = s->p_h, fmt = s->p_fmt; u64 row = s->p_row; u32 line[64];
    u64 t0; __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(t0)); u32 before = s->changed_all;
    int plain = fmt == 'BGRA' || fmt == 'BGRX' || !fmt;
    if (w > s->w) w = s->w;
    if (h > s->h) h = s->h;
    s32 cx0 = s->cur_x & ~15, cx1 = s->cur_x + (s32)s->cur_w, cy0 = s->cur_y, cy1 = s->cur_y + (s32)s->cur_h;
    for (u32 y = 0; y < h; y++) {
        const u8 *in = src + y * row; u32 *b = s->base + (u64)y * s->w; u8 *o = s->fb + (u64)y * s->pitch;
        uncached(in, (u64)w * (fmt == 'RGhA' ? 8 : 4));
        int cur = s->cur_on && (s32)y >= cy0 && (s32)y < cy1;
        for (u32 x = 0; x < w; x += 16) {
            u32 n = w - x < 16 ? w - x : 16; const u64 *p = (const u64 *)(in + x * 4); u64 *q = (u64 *)(b + x);
            if (!plain) { if (!convert(line, in + x * (fmt == 'RGhA' ? 8 : 4), n, fmt)) return; p = (const u64 *)line; }
            volatile u64 *t = cur && (s32)x >= cx0 && (s32)x < cx1 ? 0 : (volatile u64 *)(o + x * 4);     /* under the cursor: later */
            if (n == 16) {
                u64 a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3], a4 = p[4], a5 = p[5], a6 = p[6], a7 = p[7];
                if (!((a0 ^ q[0]) | (a1 ^ q[1]) | (a2 ^ q[2]) | (a3 ^ q[3]) | (a4 ^ q[4]) | (a5 ^ q[5]) | (a6 ^ q[6]) | (a7 ^ q[7]))) continue;
                q[0] = a0; q[1] = a1; q[2] = a2; q[3] = a3; q[4] = a4; q[5] = a5; q[6] = a6; q[7] = a7; s->changed_all++;
                if (t) { t[0] = a0; t[1] = a1; t[2] = a2; t[3] = a3; t[4] = a4; t[5] = a5; t[6] = a6; t[7] = a7; }
            } else for (u32 i = 0; i < n; i++) { u32 v = ((const u32 *)p)[i]; ((u32 *)q)[i] = v; if (t) ((volatile u32 *)t)[i] = v; }
        }
    }
    if (s->cur_on) compose(s, cx0, cy0, (cx1 + 15) & ~15, cy1);
    __asm__ volatile("dsb st");
    u64 t1; __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(t1)); t1 -= t0; s->swap_t += t1; if (t1 > s->swap_max) s->swap_max = t1;
    if (s->changed_all != before) s->real++;
}
static void copy_call(void *arg, void *unused) {
    State *s = arg; (void)unused;
    IOLockLock(s->lock); copy_frame(s); __atomic_store_n(&s->copying, 0, __ATOMIC_RELEASE); IOLockUnlock(s->lock);
}

/* Replaces program_hardware_swap_gated(IOSurface *): queue the copy of this frame. 1: dsp_tick() completes the swap once
 * the copy is done. Apple's queue keeps the surface until then. */
u64 dsp_swap(void *d, void *surf) {
    State *s = state(d); const u8 *src = surf ? surface_pixels(s, surf) : 0;
    if (!src) return 0;
    u32 w = SURFACE_W(surf), h = SURFACE_H(surf), fmt = SURFACE_FORMAT(surf); u64 row = SURFACE_ROW(surf);
    if (!(fmt == 'BGRA' || fmt == 'BGRX' || !fmt || fmt == 'RGhA' || fmt == 'l10r' || fmt == 'w30r' || fmt == 'R10k')) return 0;
    if (s->frames++ < 3) say("dsp: swap %u: %ux%u, %u bytes per row, format %x\n", s->frames, w, h, row, fmt);
    /* Frames 4, 8, 16 ... 1024 and then every 1024th: how many, how much of the screen changed, a pixel of the middle. */
    if (s->frames >= 4 && (!(s->frames & (s->frames - 1)) || !(s->frames & 1023)))
        say("dsp: %u frames, %u blocks of 16 pixels changed so far, middle pixel %x\n", s->frames, s->changed_all, ((const u32 *)(src + (h / 2) * row))[w / 2], 0, 0);
    IOLockLock(s->lock);                                     /* waits for a copy still running (none should be) */
    take_screen(s);
    s->p_src = src; s->p_w = w; s->p_h = h; s->p_fmt = fmt; s->p_row = row;
    if (s->call) { s->copying = 1; IOLockUnlock(s->lock); if (thread_call_enter(s->call)) { /* already queued */ } }
    else { copy_frame(s); IOLockUnlock(s->lock); }
    return s->busy = 1;
}

/* Replaces program_hardware_cursor_gated(IOSurface *, int x, int y): the cursor is a plane of its own. 0: nothing left to do. */
u64 dsp_cursor(void *d, void *surf, s32 x, s32 y) {
    State *s = state(d); IOLockLock(s->lock);                /* the copy of a frame may be drawing the cursor right now */
    s32 ox = s->cur_x, oy = s->cur_y, ow = s->cur_on ? s->cur_w : 0, oh = s->cur_h; int fresh = 0;
    const u8 *src = 0; u32 seed = 0;
    if (surf) {
        seed = lockSeed(surf);
        if (surf != s->cur_surface || seed != s->cur_seed) {
            src = surface_pixels(s, surf); u32 fmt = SURFACE_FORMAT(surf); if (fmt != 'BGRA') src = 0;
            if (src) {
                u64 row = SURFACE_ROW(surf); s->cur_w = SURFACE_W(surf) < CUR ? SURFACE_W(surf) : CUR; s->cur_h = SURFACE_H(surf) < CUR ? SURFACE_H(surf) : CUR;
                uncached(src, row * s->cur_h);
                for (u32 j = 0; j < s->cur_h; j++) for (u32 i = 0; i < s->cur_w; i++) s->cursor[j * CUR + i] = ((const u32 *)(src + j * row))[i];
                s->cur_surface = surf; s->cur_seed = seed; fresh = 1;
            } else surf = 0;
        }
    }
    u32 was = s->cur_on; s->cur_on = surf != 0; s->cur_x = x; s->cur_y = y;
    if (s->on && (fresh || was != s->cur_on || ox != x || oy != y)) {
        if (ow) compose(s, ox, oy, ox + ow, oy + oh);
        compose_cursor(s); __asm__ volatile("dsb st");
    }
    IOLockUnlock(s->lock);
    return 0;
}

/* Replaces the block of the 16 ms timer that swap_begin_gated() keeps armed: finish the frame shown by dsp_swap(), start the next. */
void dsp_tick(void *block) {
    void *d = PTR(block, 32); State *s = state(d);
    if (++s->ticks % 62 == 0) { u32 k = s->real - s->sec0; if (k > s->best) s->best = k; s->sec0 = s->real; }   /* 62 ticks of 16 ms: about a second */
    if (s->ticks % 3750 == 0) {
        /* frames: swaps; changed: those that changed at least one pixel (the real ones); copy: microseconds per swap (the counter runs at 24 MHz: el2/board.c) */
        u32 n = s->frames - s->frames0;
        /* fps: frames that changed the screen, per second, on average over the minute and in its best second */
        say("dsp: last minute: %u frames, %u changed, copy %u us average %u us longest\n", n, s->real - s->real0, n ? (u32)(s->swap_t / n / 24) : 0, (u32)(s->swap_max / 24), 0);
        say("dsp: fps average %u.%u best second %u\n", (s->real - s->real0) / 60, (s->real - s->real0) % 60 / 6, s->best, 0, 0);
        s->frames0 = s->frames; s->real0 = s->real; s->swap_t = s->swap_max = 0; s->best = 0;
    }
    if (s->busy && !__atomic_load_n(&s->copying, __ATOMIC_ACQUIRE)) { s->busy = 0; CALL(void, VT(d, 407), void *)(d); }
    CALL(void, VT(d, 402), void *)(d);
}

/* Replaces setupSharedState(): what the host would write there about its display. */
u64 dsp_shared(void *d) {
    State *s = state(d); u8 *h = s->shared; static const char name[] = "Pi HDMI";
    static const u32 colours[] = {0x3f23d70a, 0x3ea8f5c3, 0x3e99999a, 0x3f19999a, 0x3e19999a, 0x3d75c28f, 0x3ea01a37, 0x3ea872b0};      /* sRGB, D65 */
    FLD(h, 0, u32) = 1; for (u32 i = 0; i < sizeof name; i++) h[4 + i] = name[i];
    FLD(h, 20, u16) = s->w * 277 / 1000; FLD(h, 22, u16) = s->h * 277 / 1000;                       /* millimetres, at 92 dots per inch */
    FLD(h, 24, u16) = CUR; FLD(h, 26, u16) = CUR;
    for (u32 i = 0; i < 8; i++) FLD(h, 44 + 4 * i, u32) = colours[i];
    FLD(h, 76, u32) = ~0u; h[80] = 1; h[81] = 1;
    FLD(h, 96, u32) = 1;                                    /* no random UUID: dsp_online() sets a fixed one */
    FLD(h, 520, u16) = 1; FLD(h, 528, u16) = s->w; FLD(h, 530, u16) = s->h; FLD(h, 532, u32) = 60 << 16;
    FLD(h, 0xe00, u32) = ~0u;
    FLD(d, D_SHARED, u8 *) = h; return 1;
}
/* Replaces handleHostInterrupt(): start_hardware() triggers it once, when the work loop runs. */
void dsp_online(void *d) {
    if (PTR(d, 10544)) return;
    setString(d, "IOMFBUUID", "4D414C55-4D50-4934-8000-48444D490001"); setBool(d, "external", 1);
    createDisplayAttributes(d);
    say("dsp: display online, %ux%u\n", state(d)->w, state(d)->h, 0, 0, 0);
}

/* ---- self-test: boot argument dsptest=1 ----
 * Does from a kernel thread what WindowServer does: finds the display by its class, opens it, and shows frames of two
 * alternating IOSurfaces with a moving box and a cursor, through Apple's swap queue, until the machine is turned off. */
#define IOSleep CALL(void, 0xfffffe00084e8e98, u32)
#define number(v) CALL(void *, 0xfffffe00084af4e8, u64, u32)(v, 32)
#define setObject CALL(int, 0xfffffe000847be54, void *, const char *, void *)
static void *new_surface(void *root, void *task, u32 w, u32 h) {
    void *dict = CALL(void *, 0xfffffe000847e358, u32)(4);
    setObject(dict, "IOSurfaceWidth", number(w)); setObject(dict, "IOSurfaceHeight", number(h));
    setObject(dict, "IOSurfaceBytesPerElement", number(4)); setObject(dict, "IOSurfacePixelFormat", number('BGRA'));
    return CALL(void *, 0xfffffe0009abab98, void *, void *, void *)(root, task, dict);
}
static u8 *writable(void *surf) { void *m = SURFACE_MD(surf) ? mapMemory(SURFACE_MD(surf), 0) : 0; return m ? mapAddress(m) + SURFACE_OFFSET(surf) : 0; }
static void scene(u32 *p, u32 row, u32 w, u32 h, u32 n) {
    static const u32 bars[] = {0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x202020};
    u32 bx = (w - w / 4) * n / 90, by = h / 3, bw = w / 4, bh = h / 3;                       /* n: 0..90 */
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
        u32 v = (x * 90 / w + 20) << 16 | (y * 80 / h + 30) << 8 | (200 - y * 90 / h);
        if (y < h / 8) v = bars[x * 8 / w];
        if (x >= bx && x < bx + bw && y >= by && y < by + bh) v = y < by + 24 ? 0xd0d0d0 : 0xf6f6f6;
        p[y * (row / 4) + x] = v | 0xff000000;
    }
}
static void self_test(void *arg, int wait) {
    void *mine = arg, *uc = 0, *surf[2], *cur; u8 *px[2]; (void)wait;
    IOSleep(3000);
    void *match = CALL(void *, 0xfffffe000852053c, const char *, void *)("IOMobileFramebuffer", 0);
    void *d = CALL(void *, 0xfffffe000852021c, void *, u64)(match, 10000000000UL);
    void *task = CALL(void *, 0xfffffe0007e1b44c, void)();
    u32 rc = d ? CALL(u32, VT(d, 245), void *, void *, void *, u32, void **)(d, task, task, 0, &uc) : ~0u;
    say("dsp: test: matching found %lx (ours %lx), open %x\n", (u64)d, (u64)mine, rc, 0, 0);
    u32 *rec = IOMallocZeroData(0x1000); if (!d || !rec) return;
    u32 w = FLD(d, 6088, u32), h = FLD(d, 6092, u32); void *root = PTR(d, 5912);
    for (int i = 0; i < 2; i++) { surf[i] = new_surface(root, task, w, h); px[i] = surf[i] ? writable(surf[i]) : 0; if (!px[i]) { say("dsp: test: no surface\n", 0, 0, 0, 0, 0); return; } }
    cur = new_surface(root, task, 32, 32); u32 *c = cur ? (u32 *)writable(cur) : 0; if (!c) return;
    for (u32 y = 0; y < 24; y++) for (u32 x = 0; x <= y && x < 16; x++) c[y * (SURFACE_ROW(cur) / 4) + x] = x == 0 || x == y || y == 23 || x == 15 ? 0xffffffff : 0xff000000;
    u64 t0, t1, hz, shown0; u32 said = 0; __asm__ volatile("mrs %0, cntfrq_el0\nisb\nmrs %1, cntvct_el0" : "=r"(hz), "=r"(t0));
    shown0 = state(d)->frames; u32 drawn0 = 0;
    for (u32 n = 0;; n++) {                                  /* forever: the box goes right and back, the cursor along a diagonal */
        u32 id = 0, a, b, k = n % 180, m = k < 90 ? k : 180 - k, before = __atomic_load_n(&state(d)->frames, __ATOMIC_RELAXED);
        scene((u32 *)px[n & 1], SURFACE_ROW(surf[n & 1]), w, h, m);
        a = CALL(u32, VT(d, 281), void *, u32 *, void *)(d, &id, uc);
        for (u32 i = 0; i < 0x400; i++) rec[i] = 0;
        rec[152 / 4] = id; rec[332 / 4] = rec[336 / 4] = 3;                                        /* both layers */
        rec[0x9c / 4] = CALL(u32, 0xfffffe0009aaa964, void *)(surf[n & 1]); rec[0xa0 / 4] = CALL(u32, 0xfffffe0009aaa964, void *)(cur);
        rec[0xac / 4 + 2] = rec[0x10c / 4 + 2] = w; rec[0xac / 4 + 3] = rec[0x10c / 4 + 3] = h;      /* source and destination: x, y, w, h */
        rec[0xbc / 4 + 2] = rec[0x11c / 4 + 2] = 32; rec[0xbc / 4 + 3] = rec[0x11c / 4 + 3] = 32;
        rec[0x11c / 4] = w / 4 + m * w / 200; rec[0x11c / 4 + 1] = h / 4 + m * h / 200;
        b = CALL(u32, VT(d, 282), void *, void *, void *, u32 *)(d, rec, uc, 0);
        if (n < 3 || a || b) say("dsp: test: frame %u, start %x, submit %x, swap %u\n", n, a, b, id, 0);
        if (a || b) break;
        /* Draw the next frame only once this one is on the screen: otherwise Apple's queue drops frames and the box jumps. */
        for (u32 i = 0; i < 100 && __atomic_load_n(&state(d)->frames, __ATOMIC_RELAXED) == before; i++) IOSleep(1);
        for (u32 i = 0; i < 100 && __atomic_load_n(&state(d)->busy, __ATOMIC_RELAXED); i++) IOSleep(1);
        __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(t1));
        if (t1 - t0 >= (said < 3 ? 10 : 60) * hz) {                                               /* every 10 s, later every minute */
            u32 shown = state(d)->frames - shown0;
            say("dsp: test: %u frames drawn, %u shown in %u ms\n", n + 1 - drawn0, shown, (t1 - t0) * 1000 / hz, 0, 0);
            said++; t0 = t1; shown0 = state(d)->frames; drawn0 = n + 1;
        }
    }
    for (;;) IOSleep(1000000);
}

/* Replaces AppleParavirtGPU::start(). The GPU object only carries the fields the display reads; without a registered GPU,
 * Metal finds no device and WindowServer composes in software. */
u64 dsp_gpu_start(void *gpu, void *provider) {
    u64 size = 0, pitch = 0, fb = monitor(0, &size, &pitch), at; u32 w = size, h = size >> 32;
    if (!fb || w < 640 || h < 400) { say("dsp: no framebuffer\n", 0, 0, 0, 0, 0); return 0; }
    State *s = IOMallocZero(sizeof *s); if (!s) return 0;
    s->w = w; s->h = h; s->pitch = pitch; at = fb & 0x3fff;
    s->base = IOMallocZeroData((u64)w * h * 4 + 64); s->cursor = IOMallocZeroData(CUR * CUR * 4);
    void *md = withPhysicalAddress(fb - at, (at + pitch * h + 0x3fff) & ~0x3fffUL, 3), *m = md ? mapMemory(md, 0x400) : 0;       /* write-combining */
    if (!m || !s->base || !s->cursor) { say("dsp: no memory for the framebuffer\n", 0, 0, 0, 0, 0); return 0; }
    s->fb = mapAddress(m) + at;
    s->lock = IOLockAlloc(); if (!s->lock) return 0;
    s->call = thread_call_allocate_with_priority(copy_call, s, 0);        /* THREAD_CALL_PRIORITY_HIGH; none: copy in place */
    s->chan = s->chan_vt; s->chan_vt[47] = chan_name;
    FLD(gpu, 208, void *) = s->task; FLD(gpu, G_REGS, void *) = s; FLD(gpu, 816, u32) = 1; FLD(gpu, 0x420, void *) = &s->chan;
    FLD(gpu, 608, u16) = 4096; FLD(gpu, 610, u16) = 4096;
    void *d = newDisplay();
    if (!d || !(initDisplay(d, gpu, 0) & 1)) { say("dsp: display init failed\n", 0, 0, 0, 0, 0); return 0; }
    say("dsp: framebuffer %lx, %ux%u, %u bytes per row, mapped at %lx\n", fb, w, h, pitch, (u64)s->fb);
    if (!(CALL(u32, VT(d, 212), void *, void *)(d, gpu) & 1)) { say("dsp: attach failed\n", 0, 0, 0, 0, 0); return 0; }
    if (!(CALL(u32, VT(d, 190), void *, void *)(d, provider) & 1)) { say("dsp: start failed\n", 0, 0, 0, 0, 0); CALL(void, VT(d, 213), void *, void *)(d, gpu); return 0; }
    say("dsp: display started\n", 0, 0, 0, 0, 0);
    u32 test = 0; void *thread;
    if (CALL(int, 0xfffffe000861e2b8, const char *, void *, int)("dsptest", &test, 4) && test) CALL(int, 0xfffffe0007e30b20, void *, void *, void **)(self_test, d, &thread);
    return 1;
}
