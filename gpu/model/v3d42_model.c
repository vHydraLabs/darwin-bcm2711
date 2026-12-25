#include "v3d42_model.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define __gen_user_data void
#define __gen_address_type uint32_t
#define __gen_address_offset(reloc) (*(reloc))
#define __gen_emit_reloc(cl, reloc)
#define __gen_unpack_address(cl, s, e) (__gen_unpack_uint(cl, s, e) << (31 - (e - s)))
#undef V3D_VERSION
#define V3D_VERSION 42
#include "broadcom/common/v3d_macros.h"
#include "broadcom/cle/v3dx_pack.h"
#include "broadcom/common/v3d_tfu.h"
#include "broadcom/common/v3d_util.h"
#include "broadcom/common/v3d_tiling.h"
#include "broadcom/common/v3d_device_info.h"
#include "util/box.h"

enum { HUB = 0xfec00000, CORE = 0xfec04000, PM = 0xfe100000, ASB = 0xfec11000 };
enum { INT_STS = 0x50, INT_SET = 0x54, INT_CLR = 0x58, INT_MSK_STS = 0x5c, INT_MSK_SET = 0x60, INT_MSK_CLR = 0x64 };
enum { MMUC = 0x1000, MMU_CTL = 0x1200, MMU_PT = 0x1204, MMU_VIO_ID = 0x122c, MMU_ILLEGAL = 0x1230, MMU_VIO = 0x1234,
       MMU_DEBUG = 0x1238 };
#define PTI_LATCH (1u << 20)

static void complain(struct v3d42_model *m, const char *format, ...) {
    va_list list;
    va_start(list, format);
    fputs("MODEL: ", stderr);
    vfprintf(stderr, format, list);
    fputc('\n', stderr);
    va_end(list);
    ++m->errors;
}

static void power_up(struct v3d42_model *m) {
    memset(m->hub, 0, sizeof m->hub);
    memset(m->core, 0, sizeof m->core);
    /* what a BCM2711 answers (Mesa's drm-shim for V3D 4.2) */
    m->hub[0x08 / 4] = m->wrong_chip ? 0x12345678 : 0x42554856;
    m->hub[0x0c / 4] = 0x000e1124;
    m->hub[0x10 / 4] = 0x00000100;
    m->hub[0x14 / 4] = 0x00000e00;
    m->hub[MMU_DEBUG / 4] = 0x00000550; /* VA and PA 35 bits: a guess, Linux only prints it */
    m->core[0x00 / 4] = 0x04443356;
    m->core[0x04 / 4] = 0x81001422;
    m->core[0x08 / 4] = 0x40078121;
    memset(m->tlb, 0xff, sizeof m->tlb);
    m->waiting_for_tiles = false;
}

void v3d42_model_init(struct v3d42_model *m, uint64_t base, uint64_t size) {
    memset(m, 0, sizeof *m);
    m->base = base;
    m->size = size;
    m->cpu = calloc(1, size);
    m->dram = calloc(1, size);
    m->synced = calloc(1, size);
    m->asb_m = m->asb_s = 3; /* stopped, as after a cold start */
}
void v3d42_model_free(struct v3d42_model *m) {
    free(m->cpu);
    free(m->dram);
    free(m->synced);
}

void v3d42_model_clean(struct v3d42_model *m, uint64_t address, uint64_t bytes) {
    for (uint64_t at = address & ~63ull; at < address + bytes; at += 64) {
        if (at < m->base || at + 64 > m->base + m->size) continue;
        const uint64_t i = at - m->base;
        if (memcmp(m->cpu + i, m->synced + i, 64)) memcpy(m->dram + i, m->cpu + i, 64);
        else memcpy(m->cpu + i, m->dram + i, 64);
        memcpy(m->synced + i, m->cpu + i, 64);
    }
}

bool v3d42_model_irq(const struct v3d42_model *m) {
    return m->on && ((m->hub[INT_STS / 4] & ~m->hub[INT_MSK_STS / 4]) || (m->core[INT_STS / 4] & ~m->core[INT_MSK_STS / 4]));
}

/* ---- memory as the GPU sees it ---- */
static uint8_t *physical(struct v3d42_model *m, uint64_t pa) {
    if (pa < m->base || pa >= m->base + m->size) {
        complain(m, "the GPU reaches physical address 0x%llx, which is not memory", (unsigned long long)pa);
        return NULL;
    }
    return m->dram + (pa - m->base);
}
/* NULL and a fault when there is no page */
static uint8_t *gpu(struct v3d42_model *m, uint32_t va, bool write) {
    const uint32_t page = va >> 12;
    if (!(m->hub[MMU_CTL / 4] & 1)) {
        complain(m, "a job with the MMU off");
        return NULL;
    }
    const uint8_t *slot = physical(m, ((uint64_t)m->hub[MMU_PT / 4] << 12) + 4ull * page);
    if (!slot) return NULL;
    uint32_t entry;
    memcpy(&entry, slot, 4);
    unsigned i = 0;
    while (i < 256 && m->tlb[i].page != page)
        ++i;
    if (i < 256) {
        if (m->tlb[i].entry != entry)
            complain(m, "page 0x%x000 changed from 0x%x to 0x%x without a TLB flush", page, m->tlb[i].entry, entry);
    } else if (entry & 1u << 28) { /* only valid entries are kept */
        i = m->tlb_next++ % 256;
        m->tlb[i].page = page;
        m->tlb[i].entry = entry;
    }
    if (!(entry & 1u << 28) || (write && !(entry & 1u << 29))) {
        const bool invalid = !(entry & 1u << 28);
        m->hub[INT_STS / 4] |= invalid ? 1u << 4 : 1u << 5;
        m->hub[MMU_CTL / 4] |= invalid ? PTI_LATCH : 1u << 12;
        m->hub[MMU_VIO / 4] = va >> 3; /* a 35-bit address in 32 bits */
        ++m->faults;
        return NULL;
    }
    uint8_t *p = physical(m, ((uint64_t)(entry & 0xffffff) << 12) + (va & 4095));
    return p;
}
static bool gpu_read(struct v3d42_model *m, uint32_t va, void *to, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; ++i) {
        const uint8_t *p = gpu(m, va + i, false);
        if (!p) return false;
        ((uint8_t *)to)[i] = *p;
    }
    return true;
}

/* ---- the render list ---- */
struct render {
    struct v3d42_model *m;
    uint32_t width, height, tile_w, tile_h, clear, list, list_end;
    uint32_t super_w, super_h, across, down, columns, rows;
    bool common, colour, zs, base, grid;
    unsigned first_tiles, stored;
    uint32_t tile[64 * 64];
};

static uint32_t swap_rb(uint32_t v, bool yes) {
    return yes ? (v & 0xff00ff00) | (v >> 16 & 255) | (v & 255) << 16 : v;
}
/* a tile's list or one of the two first tiles: returns the address after the last packet, 0 after a fault */
static uint32_t run_tile(struct render *r, uint32_t at, uint32_t end, int column, int row, bool sub) {
    struct v3d42_model *m = r->m;
    bool loaded = false;
    while (at < end) {
        uint8_t b[16];
        if (!gpu_read(m, at, b, 1)) return 0;
        const uint32_t length = b[0] == V3DX(STORE_TILE_BUFFER_GENERAL_opcode)   ? V3DX(STORE_TILE_BUFFER_GENERAL_length)
                                : b[0] == V3DX(LOAD_TILE_BUFFER_GENERAL_opcode)  ? V3DX(LOAD_TILE_BUFFER_GENERAL_length)
                                : b[0] == V3DX(CLEAR_TILE_BUFFERS_opcode)        ? V3DX(CLEAR_TILE_BUFFERS_length)
                                : b[0] == V3DX(PRIM_LIST_FORMAT_opcode)          ? V3DX(PRIM_LIST_FORMAT_length)
                                : b[0] == V3DX(SET_INSTANCEID_opcode)            ? V3DX(SET_INSTANCEID_length)
                                : b[0] == V3DX(BRANCH_TO_IMPLICIT_TILE_LIST_opcode) ? V3DX(BRANCH_TO_IMPLICIT_TILE_LIST_length)
                                                                                 : 1;
        if (!gpu_read(m, at, b, length)) return 0;
        at += length;
        switch (b[0]) {
        case V3DX(TILE_COORDINATES_IMPLICIT_opcode):
            break;
        case V3DX(END_OF_LOADS_opcode):
            loaded = true;
            break;
        case V3DX(LOAD_TILE_BUFFER_GENERAL_opcode): {
            struct V3DX(LOAD_TILE_BUFFER_GENERAL) l;
            V3DX(LOAD_TILE_BUFFER_GENERAL_unpack)(b, &l);
            if (loaded) complain(m, "load after End of loads");
            if (l.buffer_to_load != RENDER_TARGET_0 || l.input_image_format != V3D_OUTPUT_IMAGE_FORMAT_RGBA8 || l.flip_y ||
                (l.memory_format != V3D_MEMORY_FORMAT_RASTER && l.memory_format != V3D_MEMORY_FORMAT_UIF_NO_XOR)) {
                complain(m, "a load the model does not know");
                break;
            }
            for (uint32_t y = 0; y < r->tile_h && row * r->tile_h + y < r->height; ++y) {
                for (uint32_t x = 0; x < r->tile_w && column * r->tile_w + x < r->width; ++x) {
                    const uint32_t px = column * r->tile_w + x, py = row * r->tile_h + y;
                    uint32_t offset = py * l.height_in_ub_or_stride + 4 * px;
                    if (l.memory_format == V3D_MEMORY_FORMAT_UIF_NO_XOR) {
                        /* columns of four UIF blocks (each 8x8 pixels, 256 bytes); in a block four utiles of 4x4 */
                        const uint32_t bx = px / 8, by = py / 8;
                        offset = (bx / 4 * 4 * l.height_in_ub_or_stride + by * 4 + bx % 4) * 256 +
                                 ((py / 4 & 1) * 2 + (px / 4 & 1)) * 64 + (py & 3) * 16 + (px & 3) * 4;
                    }
                    uint32_t v;
                    if (!gpu_read(m, l.address + offset, &v, 4)) return 0;
                    r->tile[y * 64 + x] = swap_rb(v, l.r_b_swap);
                }
            }
            break;
        }
        case V3DX(STORE_TILE_BUFFER_GENERAL_opcode): {
            struct V3DX(STORE_TILE_BUFFER_GENERAL) s;
            V3DX(STORE_TILE_BUFFER_GENERAL_unpack)(b, &s);
            if (!loaded) complain(m, "store before End of loads");
            if (s.buffer_to_store == NONE) break;
            if (s.buffer_to_store != RENDER_TARGET_0 || s.output_image_format != V3D_OUTPUT_IMAGE_FORMAT_RGBA8 ||
                s.flip_y || s.memory_format != V3D_MEMORY_FORMAT_RASTER || s.clear_buffer_being_stored || !sub) {
                complain(m, "a store the model does not know");
                break;
            }
            for (uint32_t y = 0; y < r->tile_h && row * r->tile_h + y < r->height; ++y) {
                for (uint32_t x = 0; x < r->tile_w && column * r->tile_w + x < r->width; ++x) {
                    const uint32_t v = swap_rb(r->tile[y * 64 + x], s.r_b_swap);
                    const uint32_t to = s.address + (row * r->tile_h + y) * s.height_in_ub_or_stride + 4 * (column * r->tile_w + x);
                    uint8_t *p = gpu(m, to, true);
                    if (!p) return 0;
                    memcpy(p, &v, 4);
                }
            }
            ++r->stored;
            break;
        }
        case V3DX(CLEAR_TILE_BUFFERS_opcode):
            if (b[1] & 1)
                for (unsigned i = 0; i < 64 * 64; ++i)
                    r->tile[i] = r->clear;
            break;
        case V3DX(END_OF_TILE_MARKER_opcode):
            if (!sub) return at;
            break;
        case V3DX(RETURN_FROM_SUB_LIST_opcode):
            if (!sub) complain(m, "Return from sub-list outside one");
            return at;
        /* geometry: the binned triangles would change the tile here */
        case V3DX(PRIM_LIST_FORMAT_opcode):
        case V3DX(SET_INSTANCEID_opcode):
        case V3DX(BRANCH_TO_IMPLICIT_TILE_LIST_opcode):
            if (!loaded || !sub) complain(m, "geometry before End of loads or outside the tile's list");
            break;
        default:
            complain(m, "packet %u in a tile list", b[0]);
            return at;
        }
    }
    complain(m, "a tile's list ends without its last packet");
    return at;
}

/* false after a fault */
static bool run_render(struct v3d42_model *m, uint32_t at, uint32_t end) {
    static struct render r;
    memset(&r, 0, sizeof r);
    r.m = m;
    for (unsigned i = 0; i < 64 * 64; ++i)
        r.tile[i] = 0xbad00bad; /* nobody cleared it yet */
    bool finished = false;
    while (at < end && !finished) {
        uint8_t b[16];
        if (!gpu_read(m, at, b, 2)) return false;
        const uint32_t start = at;
        switch (b[0]) {
        case V3DX(TILE_RENDERING_MODE_CFG_COMMON_opcode):
            if (!gpu_read(m, at, b, 9)) return false;
            at += 9;
            if (r.zs) complain(m, "configuration after the clear values of Z and stencil");
            if ((b[1] & 15) == 0) {
                struct V3DX(TILE_RENDERING_MODE_CFG_COMMON) c;
                V3DX(TILE_RENDERING_MODE_CFG_COMMON_unpack)(b, &c);
                const struct v3d_device_info info = {.ver = 42};
                r.common = true;
                r.width = c.image_width_pixels;
                r.height = c.image_height_pixels;
                v3d_choose_tile_size(&info, c.number_of_render_targets, c.maximum_bpp_of_all_render_targets, 0,
                                     c.multisample_mode_4x, c.double_buffer_in_non_ms_mode, &r.tile_w, &r.tile_h);
                if (c.number_of_render_targets != 1 || c.multisample_mode_4x || r.width > 4096 || r.height > 4096)
                    complain(m, "a target the model does not know");
            } else if ((b[1] & 15) == 3) {
                struct V3DX(TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART1) c;
                V3DX(TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART1_unpack)(b, &c);
                r.clear = c.clear_color_low_32_bits;
            } else if ((b[1] & 15) == 1) {
                struct V3DX(TILE_RENDERING_MODE_CFG_COLOR) c;
                V3DX(TILE_RENDERING_MODE_CFG_COLOR_unpack)(b, &c);
                r.colour = c.render_target_0_internal_type == V3D_INTERNAL_TYPE_8 && c.render_target_0_internal_bpp == V3D_INTERNAL_BPP_32;
            } else if ((b[1] & 15) == 2) {
                r.zs = true;
                if (!r.common || !r.colour) complain(m, "the render list's configuration is incomplete");
            } else {
                complain(m, "render configuration %u", b[1] & 15);
            }
            break;
        case V3DX(TILE_LIST_INITIAL_BLOCK_SIZE_opcode):
            at += 2;
            break;
        case V3DX(MULTICORE_RENDERING_TILE_LIST_SET_BASE_opcode): {
            uint32_t base;
            if (!gpu_read(m, at + 1, &base, 4) || !gpu(m, base & ~63u, false)) return false;
            r.base = true;
            at += 5;
            break;
        }
        case V3DX(MULTICORE_RENDERING_SUPERTILE_CFG_opcode): {
            struct V3DX(MULTICORE_RENDERING_SUPERTILE_CFG) c;
            if (!gpu_read(m, at, b, 9)) return false;
            V3DX(MULTICORE_RENDERING_SUPERTILE_CFG_unpack)(b, &c);
            r.super_w = c.supertile_width_in_tiles, r.super_h = c.supertile_height_in_tiles;
            r.across = c.total_frame_width_in_supertiles, r.down = c.total_frame_height_in_supertiles;
            r.columns = c.total_frame_width_in_tiles, r.rows = c.total_frame_height_in_tiles;
            r.grid = true;
            if (!r.zs || !r.tile_w || r.columns != (r.width + r.tile_w - 1) / r.tile_w ||
                r.rows != (r.height + r.tile_h - 1) / r.tile_h || r.across * r.down > 256 ||
                r.across != (r.columns + r.super_w - 1) / r.super_w || r.down != (r.rows + r.super_h - 1) / r.super_h)
                complain(m, "supertiles %ux%u of %ux%u tiles do not make %ux%u pixels", r.across, r.down, r.super_w,
                         r.super_h, r.width, r.height);
            at += 9;
            break;
        }
        case V3DX(TILE_COORDINATES_opcode):
            ++r.first_tiles;
            at = run_tile(&r, at + 4, end, 0, 0, false);
            if (!at) return false;
            break;
        case V3DX(FLUSH_VCD_CACHE_opcode):
            ++at;
            break;
        case V3DX(START_ADDRESS_OF_GENERIC_TILE_LIST_opcode):
            if (!gpu_read(m, at + 1, &r.list, 4) || !gpu_read(m, at + 5, &r.list_end, 4)) return false;
            at += 9;
            break;
        case V3DX(SUPERTILE_COORDINATES_opcode): {
            if (!gpu_read(m, at, b, 3)) return false;
            at += 3;
            if (!r.grid || !r.base || !r.list || r.first_tiles < 2) complain(m, "a supertile before the list is set up");
            if (b[1] >= r.across || b[2] >= r.down) complain(m, "supertile %u, %u is outside", b[1], b[2]);
            for (uint32_t y = b[2] * r.super_h; y < (b[2] + 1) * r.super_h && y < r.rows; ++y)
                for (uint32_t x = b[1] * r.super_w; x < (b[1] + 1) * r.super_w && x < r.columns; ++x)
                    if (!run_tile(&r, r.list, r.list_end, x, y, true)) return false;
            break;
        }
        case V3DX(END_OF_RENDERING_opcode):
            finished = true;
            ++at;
            break;
        default:
            complain(m, "packet %u at 0x%x of a render list", b[0], at);
            return true;
        }
        if (at == start) break;
    }
    if (!finished) complain(m, "a render list without End of rendering");
    return true;
}

static bool run_transfer(struct v3d42_model *m) {
    const uint32_t icfg = m->hub[0x408 / 4], ioa = m->hub[0x41c / 4], ios = m->hub[0x420 / 4];
    const uint32_t width = ios & 0xffff, height = ios >> 16, pitch = 4 * m->hub[0x414 / 4];
    const uint32_t layout = ioa >> V3D33_TFU_IOA_FORMAT_SHIFT & 7, to = ioa & ~63u;
    const uint32_t blocks = (height + 7) / 8 + (icfg >> V3D33_TFU_ICFG_OPAD_SHIFT);
    if ((icfg >> V3D33_TFU_ICFG_FORMAT_SHIFT & 15) != V3D33_TFU_ICFG_FORMAT_RASTER ||
        (icfg >> V3D33_TFU_ICFG_TTYPE_SHIFT & 127) != TEXTURE_DATA_FORMAT_RGBA8) {
        complain(m, "a transfer the model does not know: icfg 0x%x", icfg);
        return true;
    }
    if (layout < V3D33_TFU_IOA_FORMAT_LINEARTILE) {
        complain(m, "V3D 4.2's TFU cannot write layout %u", layout);
        return true;
    }
    if (layout != V3D33_TFU_IOA_FORMAT_UIF_NO_XOR) return true;
    const uint32_t bytes = (width + 31) / 32 * 32 * 4 * blocks * 8;
    uint8_t *tiled = calloc(1, bytes), *raster = calloc(1, pitch * height);
    bool ok = gpu_read(m, m->hub[0x40c / 4], raster, pitch * height);
    if (ok) {
        const struct pipe_box box = {.width = width, .height = height, .depth = 1};
        v3d_store_tiled_image(tiled, 0, raster, pitch, V3D_TILING_UIF_NO_XOR, 4, blocks * 8, &box);
        for (uint32_t i = 0; ok && i < bytes; ++i) {
            uint8_t *p = gpu(m, to + i, true);
            if (p) *p = tiled[i];
            else ok = false;
        }
    }
    free(tiled);
    free(raster);
    return ok;
}

/* a unit is done: now, or when v3d42_model_finish says so */
static void done(struct v3d42_model *m, uint32_t bit, bool core) {
    if (m->late) *(core ? &m->late_core : &m->late_hub) |= bit;
    else (core ? m->core : m->hub)[INT_STS / 4] |= bit;
}
void v3d42_model_finish(struct v3d42_model *m) {
    if (m->on) {
        m->core[INT_STS / 4] |= m->late_core;
        m->hub[INT_STS / 4] |= m->late_hub;
    }
    m->late_core = m->late_hub = 0;
}

/* ---- registers ---- */
static bool known(bool core, uint32_t reg, bool write) {
    static const uint16_t hub_rw[] = {0x408, 0x40c, 0x410, 0x414, 0x418, 0x41c, 0x420, 0x424, 0x428, 0x42c, 0x430,
                                      INT_MSK_SET, INT_MSK_CLR, MMUC, MMU_CTL, MMU_PT, 0x1214, MMU_ILLEGAL, INT_CLR};
    static const uint16_t hub_r[] = {0x08, 0x0c, 0x10, 0x14, 0x400, 0x404, INT_STS, INT_MSK_STS, MMU_VIO_ID, MMU_VIO, MMU_DEBUG};
    static const uint16_t core_rw[] = {0x18, 0x24, 0x30, 0x34, 0x38, INT_CLR, INT_MSK_SET, INT_MSK_CLR, 0x100, 0x104, 0x15c, 0x160,
                                       0x164, 0x168, 0x16c, 0x170, 0x174, 0x308, 0x30c, 0x804, 0x904, 0x908, 0x90c, 0x910,
                                       0x914, 0x918, 0x91c};
    static const uint16_t core_r[] = {0x00, 0x04, 0x08, INT_STS, INT_MSK_STS, 0x108, 0x10c, 0x110, 0x114, 0x300, 0x304, 0x800, 0x900, 0xf04, 0xf08, 0xf0c, 0xf10, 0xf20};
    const uint16_t *rw = core ? core_rw : hub_rw, *r = core ? core_r : hub_r;
    const unsigned nrw = core ? sizeof core_rw / 2 : sizeof hub_rw / 2, nr = core ? sizeof core_r / 2 : sizeof hub_r / 2;
    for (unsigned i = 0; i < nrw; ++i)
        if (rw[i] == reg) return true;
    for (unsigned i = 0; !write && i < nr; ++i)
        if (r[i] == reg) return true;
    return false;
}

static uint32_t *find(struct v3d42_model *m, uint64_t address, bool write, uint32_t *reg, bool *core) {
    *core = address >= CORE && address < CORE + 0x4000;
    if (!*core && (address < HUB || address >= HUB + 0x4000)) {
        complain(m, "no register at 0x%llx", (unsigned long long)address);
        return NULL;
    }
    *reg = (uint32_t)(address - (*core ? CORE : HUB));
    if (!m->on) {
        complain(m, "%s register 0x%x %s while the GPU is off: the bus would abort", *core ? "core" : "hub", *reg,
                 write ? "written" : "read");
        return NULL;
    }
    if (*reg & 3 || !known(*core, *reg, write)) {
        complain(m, "V3D 4.2 has no %s register 0x%x to %s", *core ? "core" : "hub", *reg, write ? "write" : "read");
        return NULL;
    }
    return (*core ? m->core : m->hub) + *reg / 4;
}

static void settle(struct v3d42_model *m) {
    const bool on = (m->grafx & 1u << 6) && !(m->asb_m & 3) && !(m->asb_s & 3);
    if (on && !m->on) power_up(m);
    if (!on && m->on) ++m->resets;
    m->on = on;
}

uint32_t v3d42_model_read(struct v3d42_model *m, uint64_t address) {
    if (address == PM + 0x10c) return m->grafx;
    if (address == ASB + 0x08) return m->asb_s;
    if (address == ASB + 0x0c) return m->asb_m;
    if (address == ASB + 0x20) return 0x62726467;
    uint32_t reg;
    bool core;
    const uint32_t *r = find(m, address, false, &reg, &core);
    return r ? *r : 0xdeadbeef;
}

void v3d42_model_write(struct v3d42_model *m, uint64_t address, uint32_t value) {
    if (address == PM + 0x10c || address == ASB + 0x08 || address == ASB + 0x0c) {
        if (value >> 24 != 0x5a) {
            complain(m, "a power register written without its password");
            return;
        }
        value &= 0xffffff;
        if (address == PM + 0x10c) {
            if ((m->grafx & 1u << 6) && !(value & 1u << 6) && !((m->asb_m & 2) && (m->asb_s & 2)))
                complain(m, "reset asserted with the bridges open");
            m->grafx = value;
        } else {
            uint32_t *bridge = address == ASB + 0x08 ? &m->asb_s : &m->asb_m;
            const uint32_t ack = m->clock_off ? *bridge & 2 : (value & 1) << 1;
            *bridge = (value & 1) | ack;
        }
        settle(m);
        return;
    }
    uint32_t reg;
    bool core;
    uint32_t *r = find(m, address, true, &reg, &core);
    if (!r) return;
    uint32_t *const block = core ? m->core : m->hub;
    switch (reg) {
    case INT_CLR:
        block[INT_STS / 4] &= ~value;
        return;
    case INT_MSK_SET:
        block[INT_MSK_STS / 4] |= value;
        return;
    case INT_MSK_CLR:
        block[INT_MSK_STS / 4] &= ~value;
        return;
    }
    if (!core) {
        switch (reg) {
        case MMU_CTL:
            if (value & 1u << 2) memset(m->tlb, 0xff, sizeof m->tlb);
            *r = value & ~(1u << 2 | PTI_LATCH | 1u << 12); /* writing back clears what was latched */
            return;
        case MMUC:
            *r = value & ~2u;
            return;
        case 0x408: /* ICFG: go */
            *r = value;
            if (m->hang) {
                --m->hang;
                return;
            }
            ++m->transfers;
            if (run_transfer(m) && (value & 1)) done(m, 1u << 1, false);
            return;
        }
    } else {
        switch (reg) {
        case 0x30: /* L2TCACTL */
            *r = 0;
            return;
        case 0x16c: /* CT1QEA */
            *r = value;
            if (m->hang) {
                --m->hang;
                return;
            }
            ++m->renders;
            if (run_render(m, m->core[0x164 / 4], value)) done(m, 1u << 0, true);
            return;
        case 0x168: /* CT0QEA */
            *r = value;
            if (m->hang) {
                --m->hang;
                return;
            }
            ++m->binnings;
            if (!(m->core[0x15c / 4] & 2) || !m->core[0x170 / 4] || !m->core[0x174 / 4])
                complain(m, "a binning job without tile memory");
            if (!gpu(m, m->core[0x160 / 4], false)) return;
            if (m->out_of_tiles) {
                m->waiting_for_tiles = true;
                done(m, 1u << 2, true);
            } else {
                done(m, 1u << 1, true);
            }
            return;
        case 0x30c: /* BPOS: overflow memory */
            *r = value;
            if (value && m->waiting_for_tiles) {
                if (!gpu(m, m->core[0x308 / 4], true)) return;
                m->waiting_for_tiles = --m->out_of_tiles != 0;
                done(m, m->waiting_for_tiles ? 1u << 2 : 1u << 1, true);
            }
            return;
        case 0x904: /* CSD_QUEUED_CFG0 */
            *r = value;
            if (m->hang) {
                --m->hang;
                return;
            }
            ++m->dispatches;
            memcpy(m->last_dispatch, &m->core[0x904 / 4], sizeof m->last_dispatch);
            if (!gpu(m, m->core[0x918 / 4] & ~63u, false)) return;
            done(m, 1u << 7, true);
            return;
        }
    }
    *r = value;
}
