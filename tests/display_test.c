/* el1/display.c against a plain model of a screen: random frames, formats, cursors and positions.
 * aarch64-linux-gnu-gcc -O2 -static -o /tmp/t tests/display_test.c && qemu-aarch64 /tmp/t */
#include "../el1/display.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define W 1000                                              /* not a multiple of 16 */
#define H 60
static void *the_map(void *md, u32 opt) { (void)opt; return md; }
static u8 *the_address(void *m) { return (u8 *)m + 0x400; }
static void drop(void *m) { (void)m; }
typedef struct { void *vt; u64 vtable[80]; u8 pad[0x400 - 81 * 8]; u8 pixels[W * H * 8 + 64]; } Memory;
typedef struct { u8 f[256]; } Surface;
static Memory *new_memory(void) {
    Memory *m = calloc(1, sizeof *m); m->vt = m->vtable; m->vtable[69] = (u64)the_map; m->vtable[39] = (u64)the_address; m->vtable[5] = (u64)drop; return m;
}
static void surface(Surface *s, Memory *m, u32 w, u32 h, u32 bpp, u32 fmt) {
    FLD(s, 48, Memory *) = m; FLD(s, 88, u64) = w; FLD(s, 96, u64) = h; FLD(s, 104, u64) = w * bpp; FLD(s, 120, u64) = 0; FLD(s, 128, u32) = fmt;
}
static u32 blend(u32 d, u32 s) {
    u32 v = 0, a = s >> 24;
    for (int i = 0; i < 32; i += 8) v |= (((s >> i & 255) * 255 + (d >> i & 255) * (255 - a) + 127) / 255 & 255) << i;
    return v;
}
int main(void) {
    static u8 display[8000], gpu[1500]; static u32 fb[W * H], want[W * H]; State *s = calloc(1, sizeof *s);
    FLD(display, D_GPU, void *) = gpu; FLD(gpu, G_REGS, void *) = s;
    s->w = W; s->h = H; s->pitch = W * 4; s->fb = (u8 *)fb; s->base = calloc(4, W * H + 16); s->cursor = calloc(4, CUR * CUR); s->on = 1; s->frames = 9;
    Memory *mem[9]; Surface surf[9]; for (int i = 0; i < 9; i++) mem[i] = new_memory();
    srand(1); int worst = 0;
    for (int e = 0; e < 31; e++) for (int m = 0; m < 1024; m++) {                                   /* every half float from 0 up */
        double v = e ? (1 + m / 1024.0) * __builtin_ldexp(1, e - 15) : 0, x = v > 1 ? 255 : v * 255; int d = abs((int)half8(e << 10 | m) - (int)(x + .5)); if (d > worst) worst = d;
    }
    if (worst > 1 || half8(0xbc00)) { printf("half8: off by %d\n", worst); return 1; }
    int cx = 0, cy = 0, cw = 0, ch = 0; u32 *cp = 0;
    for (int n = 0; n < 4000; n++) {
        int k = rand() % 8, full = rand() % 4 == 0; Memory *m = mem[k]; u32 *p = (u32 *)m->pixels;
        if (n % 3 != 2) {                                                                          /* move, change or hide the cursor */
            int kind = rand() % 8; cx = rand() % (W + 80) - 40; cy = rand() % (H + 40) - 20;
            u32 *c = (u32 *)mem[8]->pixels;
            if (!cp || kind == 1) {
                cw = 1 + rand() % 40; ch = 1 + rand() % 40; mem[8]->vt = mem[8]->vtable;
                for (int i = 0; i < cw * ch; i++) { u32 a = rand() % 3 ? 255 * (rand() & 1) : rand() % 256, v = a << 24; for (int j = 0; j < 24; j += 8) v |= (a ? rand() % (a + 1) : 0) << j; c[i] = v; }
                surface(&surf[8], mem[8], cw, ch, 4, 'BGRA'); s->cur_surface = 0; s->cur_seed = 0;       /* as if its seed had changed */
            }
            if (kind == 0) { cp = 0; dsp_cursor(display, 0, cx, cy); }
            else {
                /* lockSeed() is a kernel function: hand over an unchanged surface by presetting the state as dsp_cursor() leaves it. */
                cp = c; s32 ox = s->cur_x, oy = s->cur_y, ow = s->cur_on ? s->cur_w : 0, oh = s->cur_h;
                s->cur_w = cw; s->cur_h = ch; s->cur_on = 1; s->cur_x = cx; s->cur_y = cy;
                for (int j = 0; j < ch; j++) memcpy(s->cursor + j * CUR, c + j * cw, cw * 4);
                if (ow) compose(s, ox, oy, ox + ow, oy + oh);
                compose_cursor(s);
            }
        } else {
            int f = rand() % 3, bpp = f == 1 ? 8 : 4; u32 fmt = f == 0 ? 'BGRA' : f == 1 ? 'RGhA' : 'l10r';
            for (int i = 0; i < W * H; i++) {
                if (!full && FLD(&surf[k], 128, u32) == fmt && rand() % 50) { }
                else if (f == 1) { u16 *q = (u16 *)p + 4 * i; for (int j = 0; j < 4; j++) q[j] = rand() % 0x3c01; }
                else p[i] = rand();
                want[i] = f == 0 ? p[i] : f == 2 ? (p[i] >> 22 & 255) << 16 | (p[i] >> 12 & 255) << 8 | (p[i] >> 2 & 255) | 0xff000000
                        : half8(((u16 *)p)[4 * i]) << 16 | half8(((u16 *)p)[4 * i + 1]) << 8 | half8(((u16 *)p)[4 * i + 2]) | 0xff000000;
            }
            surface(&surf[k], m, W, H, bpp, fmt);
            if (!dsp_swap(display, &surf[k])) { printf("swap refused\n"); return 1; }
        }
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            u32 v = want[y * W + x], g = fb[y * W + x]; int i = x - cx, j = y - cy, t = 0;
            if (cp && i >= 0 && i < cw && j >= 0 && j < ch) { v = blend(v, cp[j * cw + i]); t = cp[j * cw + i] >> 24 ? 2 : 0; }
            for (int b = 0; b < 24; b += 8) if (abs((int)(v >> b & 255) - (int)(g >> b & 255)) > t) { printf("step %d: %d,%d is %08x, not %08x\n", n, x, y, g, v); return 1; }
        }
    }
    puts("display: ok"); return 0;
}
