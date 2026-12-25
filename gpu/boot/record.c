/* Record what Malum's fixed renderer (built for V3D 4.2) sends to the GPU for a small scene, so that a program without
 * an operating system can send it: record FILE. Its user client is host memory; Mesa's decoder checks every list. */
#include <IOKit/IOKitLib.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "v3d_jobs.h"
#include "renderer_check.h"
#include "scene.h"

static struct check_buffer buffers[64];
static uint32_t *seen[64]; /* what the recording has written of each */
static unsigned count, next = SCENE_MEMORY;
static uint32_t *out;
static size_t words, room;

static void word(uint32_t w) {
    if (words == room) out = realloc(out, 4 * (room = room ? 2 * room : 4096));
    out[words++] = w;
}
#define WORDS(...) \
    do { \
        const uint32_t w_[] = {__VA_ARGS__}; \
        for (unsigned i_ = 0; i_ < sizeof w_ / 4; ++i_) word(w_[i_]); \
    } while (0)
static void data(const uint32_t *p, uint32_t n) {
    while (n--) word(*p++);
}
static void test(const char *name) {
    uint32_t text[16] = {0};
    strncpy((char *)text, name, sizeof text - 1);
    const uint32_t n = (uint32_t)strlen(name) / 4 + 1;
    WORDS(SCENE_TEST, n);
    data(text, n);
}
/* everything the CPU has changed since the last job; gaps of up to four words are cheaper written */
static void changes(void) {
    for (unsigned b = 0; b < count; ++b) {
        const uint32_t *now = buffers[b].bytes, n = buffers[b].size / 4;
        for (uint32_t i = 0; i < n;) {
            if (now[i] == seen[b][i]) {
                ++i;
                continue;
            }
            uint32_t end = i + 1;
            for (uint32_t j = end; j < n && j - end < 4; ++j)
                if (now[j] != seen[b][j]) end = j + 1;
            WORDS(SCENE_WRITE, buffers[b].va + 4 * i, end - i);
            data(now + i, end - i);
            memcpy(seen[b] + i, now + i, 4 * (end - i));
            i = end;
        }
    }
}

static int scalar(unsigned method, const uint64_t *input, uint64_t *result) {
    if (method != MALUM_CREATE_BUFFER) return 0;
    assert(count < 64);
    const uint32_t bytes = ((uint32_t)*input + 16383) & ~16383u;
    buffers[count] = (struct check_buffer){count + 1, next, bytes, calloc(1, bytes)};
    seen[count] = calloc(1, bytes);
    next += bytes;
    assert(next <= SCENE_MEMORY + SCENE_MEMORY_BYTES);
    result[0] = count + 1;
    result[1] = buffers[count].va;
    result[2] = bytes;
    ++count;
    return 0;
}
static int method(unsigned selector, const void *input, uint64_t *time) {
    changes();
    *time = 1;
    if (selector == MALUM_SUBMIT_BATCH) {
        const MalumClJob *j = &((const MalumClBatch *)input)->cl;
        const struct check_job c = {j->bcl_start, j->bcl_end, j->rcl_start, j->rcl_end, j->qma, j->qms, j->qts};
        assert(!check_control_lists(&c, buffers, count));
        WORDS(SCENE_CL, j->bcl_start, j->bcl_end, j->rcl_start, j->rcl_end, j->qma, j->qms, j->qts);
    } else if (selector == MALUM_SUBMIT_CSD) {
        word(SCENE_CSD);
        data(((const MalumCsdJob *)input)->cfg, 7);
    } else {
        assert(selector == MALUM_SUBMIT_TFU);
        const MalumTfuJob *t = input;
        WORDS(SCENE_TFU, t->icfg, t->iia, t->iis, t->ica, t->iua, t->ioa, t->ios);
    }
    return 0;
}
#define IOConnectCallScalarMethod(c, s, p, n, o, count) scalar(s, p, o)
#define IOConnectMapMemory64(c, h, task, a, sz, f) ((void)(sz), *(a) = (uintptr_t)buffers[(h) - 1].bytes, 0)
#define IOConnectCallMethod(c, s, a, b, p, n, t, count, ...) ((void)(count), method(s, p, t))
#include "desktop_gpu.h"
#include "renderer/compute.h"
#include "renderer/geometry.h"
#include "renderer/texture.h"

enum { WIDTH = 960, HEIGHT = 540, FRAMES = 120 };
static MalumRenderer ctx;
static MalumGpuBuffer screen, picture, tiled;

static MalumGpuBuffer memory(uint32_t bytes) {
    MalumGpuBuffer b;
    assert(malum_allocate(1, &b, bytes));
    return b;
}
static void pixel(uint32_t x, uint32_t y, uint32_t colour, uint32_t tolerance) {
    WORDS(SCENE_PIXEL, screen.gpuVa + 4 * (y * WIDTH + x), colour, tolerance);
}

static void multiply(float *r, const float *a, const float *b) { /* columns first */
    float t[16];
    for (int c = 0; c < 4; ++c)
        for (int i = 0; i < 4; ++i) {
            t[4 * c + i] = 0;
            for (int k = 0; k < 4; ++k) t[4 * c + i] += a[4 * k + i] * b[4 * c + k];
        }
    memcpy(r, t, sizeof t);
}
/* a cube with a colour per side, turned; the second one shows the picture on every side */
static void cube(float angle, float x, float y, float size, bool textured, uint32_t vertices) {
    const float c = cosf(angle), s = sinf(angle), tc = cosf(.55f), ts = sinf(.55f), aspect = (float)WIDTH / HEIGHT;
    const float turn[16] = {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};
    const float tilt[16] = {1, 0, 0, 0, 0, tc, ts, 0, 0, -ts, tc, 0, 0, 0, 0, 1};
    const float place[16] = {size, 0, 0, 0, 0, size, 0, 0, 0, 0, size, 0, x, y, -6, 1};
    const float f = 2.4f, near = 1, far = 20;
    const float view[16] = {f / aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, far / (near - far), -1, 0, 0, near * far / (near - far), 0};
    MalumMeshUniforms u = {.lightDir = {.41f, .58f, .70f, .25f}, .camPos = {0, 0, 0, .35f}};
    multiply(u.model, tilt, turn);
    multiply(u.model, place, u.model);
    multiply(u.mvp, view, u.model);
    for (int i = 0; i < 8; ++i) { /* all of it is in view */
        float p[4];
        for (int k = 0; k < 4; ++k)
            p[k] = (i & 1 ? 1 : -1) * u.mvp[k] + (i & 2 ? 1 : -1) * u.mvp[4 + k] + (i & 4 ? 1 : -1) * u.mvp[8 + k] + u.mvp[12 + k];
        assert(fabsf(p[0]) < p[3] && fabsf(p[1]) < p[3] && p[2] > 0 && p[2] < p[3]);
    }
    uint32_t constants[44];
    memcpy(constants, &u, sizeof constants);
    MalumDraw draw = {.pipe = textured ? MALUM_MESH_SAMPLER : MALUM_MESH_LIT, .layout = &malum_mesh, .vertex = vertices,
                      .count = 36, .limit = 36, .bindings = {constants, {0}}, .depth = true, .write_depth = true};
    if (textured)
        assert(malum_sampler(&ctx, malum_texture(64, 64, malum_mip_count(64, 64)),
                             tiled.gpuVa + malum_surface(malum_texture(64, 64, malum_mip_count(64, 64))).base, true, true, true,
                             &draw.bindings.storage[0], &draw.bindings.storage[1]));
    assert(malum_draw(&ctx, draw));
}


static uint32_t cube_vertices(void) {
    static const float colour[6][3] = {{.95f, .3f, .25f}, {.25f, .75f, .35f}, {.25f, .45f, .95f}, {.95f, .8f, .2f}, {.8f, .35f, .85f}, {.2f, .8f, .85f}};
    uint32_t gpu;
    MalumMeshVertex *v = malum_vertices(&ctx, 36, sizeof *v, &gpu);
    assert(v);
    for (int side = 0; side < 6; ++side) {
        const int axis = side / 2;
        const float sign = side & 1 ? -1 : 1;
        static const int corner[6] = {0, 1, 2, 2, 1, 3};
        for (int i = 0; i < 6; ++i) {
            const float a = corner[i] & 1 ? 1 : -1, b = corner[i] & 2 ? 1 : -1;
            float p[3], n[3] = {0};
            p[axis] = n[axis] = sign;
            p[(axis + 1) % 3] = a;
            p[(axis + 2) % 3] = b * sign;
            *v++ = (MalumMeshVertex){p[0], p[1], p[2], n[0], n[1], n[2], colour[side][0], colour[side][1], colour[side][2], 1,
                                     (a + 1) / 2, (b + 1) / 2};
        }
    }
    return gpu;
}

static void frame(float angle) {
    const MalumRenderTarget target = {screen.gpuVa, 0, WIDTH, HEIGHT, 4 * WIDTH, 0xff182030, false, true};
    assert(malum_begin_pass(&ctx, target));
    /* bars of plain colours */
    static const float bars[6][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, 1, 1}, {0, 0, 0}};
    for (int i = 0; i < 6; ++i)
        assert(malum_draw_quad(&ctx, MALUM_QUAD_SOLID,
                               (MalumQuad){40 + 150 * i, 24, 130, 40, 0, 0, 1, 1, bars[i][0], bars[i][1], bars[i][2], 1},
                               (MalumBindings){0}, 0, 0));
    /* the picture read by the shader itself, magnified eight times */
    MalumQuadUniforms size = {64, 64, 64, 0, 0};
    uint32_t constants[44] = {0};
    memcpy(constants, &size, sizeof size);
    assert(malum_draw_quad(&ctx, MALUM_QUAD_BGRA, (MalumQuad){40, 380, 128, 128, 0, 0, 1, 1, 1, 1, 1, 1},
                           (MalumBindings){constants, {picture.gpuVa}}, 0, 0));
    /* and through the texture unit, from the tiled copy */
    MalumBindings b = {constants, {0}};
    const MalumTexture t = malum_texture(64, 64, malum_mip_count(64, 64));
    assert(malum_sampler(&ctx, t, tiled.gpuVa + malum_surface(t).base, true, false, true, &b.storage[0], &b.storage[1]));
    assert(malum_draw_quad(&ctx, MALUM_QUAD_SAMPLER, (MalumQuad){792, 380, 128, 128, 0, 0, 1, 1, 1, 1, 1, 1}, b, 0, 0));
    /* half-transparent white over the background */
    assert(malum_draw_quad(&ctx, MALUM_QUAD_SOLID, (MalumQuad){792, 330, 128, 30, 0, 0, 1, 1, 1, 1, 1, .5f},
                           (MalumBindings){0}, 0, 2));
    const uint32_t vertices = cube_vertices();
    cube(angle, -1.9f, -.1f, .8f, false, vertices);
    cube(-angle, 1.9f, -.1f, .8f, true, vertices);
    assert(malum_end_pass(&ctx, NULL));
    WORDS(SCENE_SHOW, screen.gpuVa, WIDTH, HEIGHT, 4 * WIDTH);
}

int main(int n, char **args) {
    assert(n == 2);
    word(SCENE_MAGIC);
    const MalumGpuInfo info = {.ver = V3D_VERSION, .iprev = 14};
    assert(malum_initialize(&ctx, 1, &info));

    /* compute: 16-wide threads in groups of 64, buffers through the TMU */
    test("compute, fill 1000 words");
    const MalumGpuBuffer result = memory(8192), x = memory(8192), y = memory(8192);
    enum { N = 1000 };
    uint32_t expected[N + 24] = {0};
    for (unsigned i = 0; i < N; ++i) expected[i] = 0x600df00d;
    uint32_t constants[44] = {N, 0x600df00d};
    const uint32_t handles[3] = {0};
    assert(malum_compute(&ctx, false, (MalumBindings){constants, {result.gpuVa}}, (N + 63) / 64, handles, NULL));
    WORDS(SCENE_EXPECT, result.gpuVa, N + 24);
    data(expected, N + 24);
    test("compute, 2.5 x + y");
    constants[1] = fui(2.5f);
    for (unsigned i = 0; i < N; ++i) {
        const float a = (float)i - 300, b = 7.25f * (float)(i % 13);
        ((float *)x.cpu)[i] = a;
        ((float *)y.cpu)[i] = b;
        expected[i] = fui(2.5f * a + b);
    }
    assert(malum_compute(&ctx, true, (MalumBindings){constants, {result.gpuVa, x.gpuVa, y.gpuVa}}, (N + 63) / 64, handles, NULL));
    WORDS(SCENE_EXPECT, result.gpuVa, N + 24);
    data(expected, N + 24);

    screen = memory(4 * WIDTH * HEIGHT);
    picture = memory(64 * 64 * 4);
    const MalumTexture t = malum_texture(64, 64, malum_mip_count(64, 64));
    tiled = memory(malum_surface(t).bytes);
    for (int j = 0; j < 64; ++j)
        for (int i = 0; i < 64; ++i) {
            const int cell = (i / 16 + j / 16) & 1, edge = i < 3 || j < 3 || i > 60 || j > 60;
            const uint32_t r = edge ? 255 : cell ? 235 : 4 * (uint32_t)i, g = edge ? 255 : cell ? 235 : 4 * (uint32_t)j, bl = edge ? 255 : cell ? 235 : 190;
            ((uint32_t *)picture.cpu)[64 * j + i] = 0xff000000 | r << 16 | g << 8 | bl;
        }
    test("texture unit's copy to a tiled picture (TFU)");
    assert(malum_upload_texture(1, t, picture.gpuVa, tiled.gpuVa + malum_surface(t).base, 64));

    test("drawing: background");
    frame(.6f);
    pixel(5, 5, 0xff182030, 0);
    pixel(955, 535, 0xff182030, 0);
    pixel(480, 200, 0xff182030, 0);
    test("drawing: plain colours");
    static const uint32_t bars[6] = {0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffff00, 0xffffffff, 0xff000000};
    for (int i = 0; i < 6; ++i) {
        pixel(41 + 150 * i, 25, bars[i], 1);
        pixel(168 + 150 * i, 62, bars[i], 1);
        pixel(38 + 150 * i, 44, 0xff182030, 0);
    }
    test("drawing: blending");
    pixel(850, 345, 0xff8c9098, 2);
    static const int points[][2] = {{24, 24}, {8, 24}, {40, 10}, {56, 56}, {20, 8}, {33, 47}};
    for (int which = 0; which < 2; ++which) {
        test(which ? "drawing: texture unit" : "drawing: picture read by the shader");
        for (unsigned i = 0; i < sizeof points / sizeof *points; ++i) {
            const int u = points[i][0], v = points[i][1];
            /* two pixels per texel; what the shader mixes there is within a step of the gradient */
            pixel((which ? 792 : 40) + 2 * u, 380 + 2 * v, ((uint32_t *)picture.cpu)[64 * v + u], which ? 2 : 6);
        }
    }

    word(SCENE_LOOP);
    for (int i = 1; i <= FRAMES; ++i) frame(.6f + 6.2831853f * (float)(i % FRAMES) / FRAMES);
    word(SCENE_END);
    FILE *f = fopen(args[1], "wb");
    assert(f && fwrite(out, 4, words, f) == words && !fclose(f));
    printf("%u jobs' worth of recording: %zu bytes, %u KiB of memory\n", FRAMES + 4, 4 * words, (next - SCENE_MEMORY) / 1024);
}
