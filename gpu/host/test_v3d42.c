/* v3d42.h against Mesa's packet encoder (through Malum's fixed renderer) and against the model. */
#pragma clang diagnostic ignored "-Wunused-variable"
#include <IOKit/IOKitLib.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define IOConnectCallScalarMethod(...) 0
#define IOConnectMapMemory64(...) 0
#define IOConnectCallMethod(...) 0
#include "renderer/pass.h"

#include "../model/v3d42_model.h"
#include "../v3d42/v3d42.h"

enum { RAM = 0x10000000, SIZE = 64 << 20, TABLE = RAM, SCRATCH = RAM + (4 << 20), LISTS = RAM + (5 << 20),
       TILES = RAM + (6 << 20), FROM = RAM + (16 << 20), TO = RAM + (32 << 20) };
static struct v3d42_model model;

static uint32_t rd(void *ctx, enum v3d42_block block, uint32_t offset) {
    static const uint32_t at[] = {V3D42_HUB_PA, V3D42_CORE_PA, V3D42_PM_PA, V3D42_ASB_PA};
    return v3d42_model_read(ctx, (uint64_t)at[block] + offset);
}
static void wr(void *ctx, enum v3d42_block block, uint32_t offset, uint32_t value) {
    static const uint32_t at[] = {V3D42_HUB_PA, V3D42_CORE_PA, V3D42_PM_PA, V3D42_ASB_PA};
    v3d42_model_write(ctx, (uint64_t)at[block] + offset, value);
}
static uint64_t waited;
static void delay(void *ctx, uint32_t us) {
    (void)ctx;
    waited += us;
}
static const struct v3d42 gpu = {&model, rd, wr, delay};

static void encoding(void) {
    static uint8_t mine[V3D42_LIST_BYTES], theirs[4096];
    unsigned lists = 0;
    for (uint32_t w = 1; w <= 4096; w = w < 130 ? w + 1 : w + 211) {
        for (uint32_t h = 1; h <= 4096; h = h < 130 ? h + 7 : h + 293) {
            for (int load = 0; load < 2; ++load) {
                MalumRenderer ctx = {0};
                ctx.rendering = (MalumGpuBuffer){2, 0x200000, sizeof theirs, theirs};
                ctx.tiles.gpuVa = 0xa00000;
                ctx.pass.target = (MalumRenderTarget){0x700000, 0, w, h, 4 * w + 64, 0x44332211, load, false};
                memset(theirs, 0, sizeof theirs);
                memset(mine, 0, sizeof mine);
                malum_render_list(&ctx);
                const struct v3d42_picture p = {.target = 0x700000, .target_pitch = 4 * w + 64, .source = load ? 0x700000 : 0,
                                                .source_pitch = load ? 4 * w + 64 : 0, .width = w, .height = h,
                                                .colour = 0x44332211, .tiles = 0xa00000};
                const uint32_t end = v3d42_picture_list(mine, 0x200000, &p);
                assert(end > 0x200000 + V3D42_LIST_RENDER && end <= 0x200000 + V3D42_LIST_BYTES);
                /* theirs has the render list at 256: only the addresses in the lists differ */
                const uint32_t bytes = end - 0x200000 - V3D42_LIST_RENDER;
                assert(malum_stream_end(&ctx.pass.rendering) - ctx.pass.rendering.gpuBase == bytes);
                assert(!memcmp(mine, theirs, V3D42_LIST_RENDER));
                for (uint32_t i = 0; i < bytes; ++i) {
                    if (mine[V3D42_LIST_RENDER + i] == theirs[MALUM_RENDER_OFFSET + i]) continue;
                    printf("%ux%u: byte %u of the render list is %02x, not %02x\n", w, h, i, mine[V3D42_LIST_RENDER + i],
                           theirs[MALUM_RENDER_OFFSET + i]);
                    exit(1);
                }
                ++lists;
            }
        }
    }
    printf("%u render lists are byte for byte Mesa's\n", lists);
}

static void map(uint32_t va, uint64_t pa, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; i += 4096) {
        const uint32_t entry = (uint32_t)((pa + i) >> 12) | V3D42_PTE_VALID | V3D42_PTE_WRITE;
        memcpy(model.dram + (TABLE - RAM) + (va + i) / 4096 * 4, &entry, 4);
    }
}
static uint32_t *at(uint32_t pa) {
    return (uint32_t *)(model.cpu + (pa - RAM));
}

static void pictures(void) {
    static const uint32_t sizes[][2] = {{1, 1}, {64, 64}, {65, 63}, {200, 120}, {1024, 768}, {1920, 1080}, {4096, 17}, {31, 4096}};
    for (unsigned n = 0; n < sizeof sizes / sizeof *sizes; ++n) {
        for (int copy = 0; copy < 2; ++copy) {
            const uint32_t w = sizes[n][0], h = sizes[n][1], pitch = 4 * w + 16;
            const struct v3d42_picture p = {.target = TO + 64, .target_pitch = pitch, .source = FROM,
                                            .source_pitch = copy ? 4 * w + 4 : 0, .width = w, .height = h,
                                            .colour = 0x80112233 + n, .tiles = TILES};
            for (uint32_t i = 0; i < (pitch * h + 4096) / 4; ++i)
                at(TO)[i] = 0xcafe0000 + i, at(FROM)[i] = i * 2654435761u;
            const uint32_t end = v3d42_picture_list(at(LISTS), LISTS, &p);
            v3d42_model_clean(&model, LISTS, V3D42_LIST_BYTES);
            v3d42_model_clean(&model, FROM, pitch * h + 4096);
            v3d42_model_clean(&model, TO, pitch * h + 4096);
            v3d42_invalidate_caches(&gpu);
            v3d42_start_render(&gpu, LISTS + V3D42_LIST_RENDER, end);
            assert(v3d42_wait(&gpu, V3D42_CORE, V3D42_INT_STS, V3D42_INT_FRDONE, V3D42_INT_FRDONE, 1));
            v3d42_wr(&gpu, V3D42_CORE, V3D42_INT_CLR, V3D42_INT_FRDONE);
            v3d42_model_clean(&model, TO, pitch * h + 4096);
            for (uint32_t i = 0; i < (pitch * h + 4096) / 4; ++i) {
                const uint32_t j = i - 16, x = j % (pitch / 4), y = j / (pitch / 4);
                const uint32_t want = i >= 16 && x < w && y < h ? (copy ? at(FROM)[y * (w + 1) + x] : p.colour) : 0xcafe0000 + i;
                assert(at(TO)[i] == want);
            }
        }
    }
    assert(!model.errors && !model.faults);
    puts("the model fills and copies pictures of every shape right, and nothing around them");
}

static void refusals(void) {
    static uint8_t list[V3D42_LIST_BYTES];
    const struct v3d42_picture good = {.target = 0x700000, .target_pitch = 256, .width = 64, .height = 64, .tiles = 0x1000};
    assert(v3d42_picture_list(list, 0x200000, &good));
    struct v3d42_picture p;
#define REFUSED(change) (p = good, change, assert(!v3d42_picture_list(list, 0x200000, &p)))
    REFUSED(p.width = 0);
    REFUSED(p.height = 0);
    REFUSED(p.width = 4097);
    REFUSED(p.height = 4097);
    REFUSED(p.target_pitch = 252);
    REFUSED(p.target_pitch = 1 << 20);
    REFUSED(p.target_pitch = 258);
    REFUSED(p.target = 0x700002);
    REFUSED(p.source_pitch = 252);
    REFUSED((p.source_pitch = 256, p.source = 1));
    REFUSED(p.tiles = 0x1010);
}

static void hardware(void) {
    struct v3d42_ident id;
    assert(v3d42_power_on(&gpu) && v3d42_identify(&gpu, &id));
    assert(id.version == 42 && id.revision == 14 && id.cores == 1 && id.slices == 2 && id.qpus == 8 && id.vpm_bytes == 65536);
    map(LISTS, LISTS, SIZE - (LISTS - RAM));
    assert(v3d42_start_mmu(&gpu, TABLE, SCRATCH));
    assert(!model.errors);
    pictures();

    /* an unmapped address: a fault and no completion; a reset makes it work again */
    const struct v3d42_picture lost = {.target = 0xe0000000, .target_pitch = 256, .width = 64, .height = 64, .tiles = TILES};
    uint32_t end = v3d42_picture_list(at(LISTS), LISTS, &lost);
    v3d42_model_clean(&model, LISTS, V3D42_LIST_BYTES);
    v3d42_start_render(&gpu, LISTS + V3D42_LIST_RENDER, end);
    assert(!v3d42_wait(&gpu, V3D42_CORE, V3D42_INT_STS, V3D42_INT_FRDONE, V3D42_INT_FRDONE, 1000));
    assert(v3d42_rd(&gpu, V3D42_HUB, V3D42_INT_STS) == V3D42_HUB_INT_PTI);
    assert(model.faults == 1);
    model.faults = 0;
    assert(v3d42_reset(&gpu) && model.resets == 1);
    assert(!v3d42_rd(&gpu, V3D42_HUB, V3D42_MMU_CTL) && !v3d42_rd(&gpu, V3D42_HUB, V3D42_INT_STS));
    assert(v3d42_start_mmu(&gpu, TABLE, SCRATCH));
    pictures();

    /* the rest of the jobs only need to arrive in the right registers */
    const uint32_t cfg[7] = {1, 2, 3, 4, 5, LISTS, 7};
    v3d42_start_compute(&gpu, cfg);
    assert(v3d42_rd(&gpu, V3D42_CORE, V3D42_INT_STS) == V3D42_INT_CSDDONE && !memcmp(model.last_dispatch, cfg, sizeof cfg));
    v3d42_start_binning(&gpu, LISTS, LISTS + 64, TILES, 1 << 20, TILES + (1 << 20));
    assert(v3d42_rd(&gpu, V3D42_CORE, V3D42_INT_STS) == (V3D42_INT_CSDDONE | V3D42_INT_FLDONE));
    assert(v3d42_clean_caches(&gpu) && v3d42_flush_mmu(&gpu));
    assert(v3d42_power_off(&gpu) && !model.on && !model.errors);

    /* a bridge that never answers: a bounded wait, and the reset line stays as it was */
    model.clock_off = true;
    waited = 0;
    assert(!v3d42_power_on(&gpu) && waited < 1000 && !(model.grafx & V3D42_PM_V3DRSTN));
    model.clock_off = false;
    assert(v3d42_power_on(&gpu));
    model.clock_off = true;
    assert(!v3d42_power_off(&gpu) && (model.grafx & V3D42_PM_V3DRSTN));
    model.clock_off = false;
    model.wrong_chip = true;
    assert(v3d42_power_off(&gpu) && v3d42_power_on(&gpu) && !v3d42_identify(&gpu, &id));
    assert(!model.errors);

    /* and the model does notice what it is there for */
    assert(v3d42_power_off(&gpu));
    v3d42_rd(&gpu, V3D42_HUB, V3D42_HUB_IDENT0);
    v3d42_wr(&gpu, V3D42_PM, V3D42_PM_GRAFX, 0x40);
    assert(model.errors == 2);
    puts("power, identity, MMU, jobs, faults and reset behave (two complaints above are intended)");
}

int main(void) {
    encoding();
    refusals();
    v3d42_model_init(&model, RAM, SIZE);
    hardware();
    v3d42_model_free(&model);
}
