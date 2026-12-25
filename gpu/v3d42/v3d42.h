/* The Raspberry Pi 4's GPU (BCM2711, V3D 4.2) for code without an operating system: registers, power, MMU,
 * jobs, and render lists that clear or copy a picture. C11 and C++20, no library, no floating point.
 *
 * Used by the EL2 monitor's GPU test (el2/v3d.c) and by the V3D 4.2 build of ProjectMalum's kernel driver.
 * Register numbers and sequences are those of Linux 6.12: drivers/gpu/drm/v3d/ and
 * drivers/pmdomain/bcm/bcm2835-power.c. The packets are Mesa's (src/broadcom/cle/v3d_packet.xml, version 42):
 * gpu/host/test_v3d42.c compares every one with Mesa's encoder.
 *
 * Nothing in here has run on a Raspberry Pi 4 yet. */
#pragma once
#include <stdint.h>

/* ---- where things are (ARM physical addresses, "low peripheral" mode) ---- */
#define V3D42_HUB_PA 0xfec00000u
#define V3D42_CORE_PA 0xfec04000u
#define V3D42_PM_PA 0xfe100000u
#define V3D42_ASB_PA 0xfec11000u /* the "rpivid" bridges: V3D's moved here from PM's own on the BCM2711 */
#define V3D42_INTID 106u         /* SPI 74, level, high: one line for the hub and the core */
#define V3D42_CLOCK 5u           /* the firmware's number of the V3D clock */

enum v3d42_block { V3D42_HUB, V3D42_CORE, V3D42_PM, V3D42_ASB };

/* ---- power ---- */
enum {
    V3D42_PM_GRAFX = 0x10c,
    V3D42_PM_V3DRSTN = 1 << 6,
    V3D42_ASB_S_CTRL = 0x08,
    V3D42_ASB_M_CTRL = 0x0c,
    V3D42_ASB_ID = 0x20,
    V3D42_ASB_STOP = 1 << 0, /* request */
    V3D42_ASB_ACK = 1 << 1,  /* stopped */
};
#define V3D42_PASSWORD 0x5a000000u
#define V3D42_ASB_ID_VALUE 0x62726467u /* "brdg" */

/* ---- hub ---- */
enum {
    V3D42_HUB_IDENT0 = 0x08,
    V3D42_HUB_IDENT1 = 0x0c,
    V3D42_HUB_IDENT2 = 0x10,
    V3D42_HUB_IDENT3 = 0x14,
    V3D42_INT_STS = 0x50, /* these four are the same in the hub and in the core */
    V3D42_INT_CLR = 0x58,
    V3D42_INT_MSK_SET = 0x60,
    V3D42_INT_MSK_CLR = 0x64,
    V3D42_HUB_INT_TFUC = 1 << 1,
    V3D42_HUB_INT_CAP = 1 << 3,
    V3D42_HUB_INT_PTI = 1 << 4,
    V3D42_HUB_INT_WRV = 1 << 5,
    V3D42_HUB_INT_MMU = V3D42_HUB_INT_CAP | V3D42_HUB_INT_PTI | V3D42_HUB_INT_WRV,
    /* the TFU is at 0x700 with one register more from V3D 7.1 on */
    V3D42_TFU_CS = 0x400,
    V3D42_TFU_SU = 0x404,
    V3D42_TFU_ICFG = 0x408, /* starts the job */
    V3D42_TFU_ICFG_IOC = 1 << 0,
    V3D42_TFU_IIA = 0x40c,
    V3D42_TFU_ICA = 0x410,
    V3D42_TFU_IIS = 0x414,
    V3D42_TFU_IUA = 0x418,
    V3D42_TFU_IOA = 0x41c,
    V3D42_TFU_IOS = 0x420,
    V3D42_TFU_COEF0 = 0x424,
    V3D42_MMUC_CONTROL = 0x1000,
    V3D42_MMUC_ENABLE = 1 << 0,
    V3D42_MMUC_FLUSH = 1 << 1,
    V3D42_MMUC_FLUSHING = 1 << 2,
    V3D42_MMU_CTL = 0x1200,
    V3D42_MMU_ENABLE = 1 << 0,
    V3D42_MMU_TLB_CLEAR = 1 << 2,
    V3D42_MMU_TLB_CLEARING = 1 << 7,
    V3D42_MMU_WRV_INT = 1 << 10,
    V3D42_MMU_WRV_ABORT = 1 << 11,
    V3D42_MMU_PTI_ENABLE = 1 << 16,
    V3D42_MMU_PTI_INT = 1 << 18,
    V3D42_MMU_PTI_ABORT = 1 << 19,
    V3D42_MMU_CAP_INT = 1 << 25,
    V3D42_MMU_CAP_ABORT = 1 << 26,
    V3D42_MMU_PT_PA_BASE = 0x1204,
    V3D42_MMU_VIO_ID = 0x122c,
    V3D42_MMU_ILLEGAL_ADDR = 0x1230,
    V3D42_MMU_VIO_ADDR = 0x1234,
    V3D42_MMU_DEBUG_INFO = 0x1238,
};
#define V3D42_MMU_ILLEGAL_ENABLE (1u << 31)
#define V3D42_HUB_IDENT0_VALUE 0x42554856u /* "VHUB" */

/* a page table entry: a 4 KiB page each, one flat table for 4 GiB is 4 MiB */
#define V3D42_PTE_VALID (1u << 28)
#define V3D42_PTE_WRITE (1u << 29)

/* ---- core ---- */
enum {
    V3D42_CORE_IDENT0 = 0x00,
    V3D42_CORE_IDENT1 = 0x04,
    V3D42_CORE_IDENT2 = 0x08,
    V3D42_SLCACTL = 0x24,
    V3D42_L2TCACTL = 0x30,
    V3D42_L2T_FLUSH = 1 << 0,
    V3D42_L2T_CLEAN = 2 << 1, /* mode, with FLUSH */
    V3D42_L2T_TMU_WRITE = 1 << 8,
    V3D42_L2TFLSTA = 0x34,
    V3D42_L2TFLEND = 0x38,
    V3D42_INT_FRDONE = 1 << 0,
    V3D42_INT_FLDONE = 1 << 1,
    V3D42_INT_OUTOMEM = 1 << 2,
    V3D42_INT_GMPV = 1 << 5,
    V3D42_INT_CSDDONE = 1 << 7, /* bit 6 from V3D 7.1 on */
    V3D42_CT0CS = 0x100,
    V3D42_CT1CS = 0x104,
    V3D42_CT0EA = 0x108,
    V3D42_CT1EA = 0x10c,
    V3D42_CT0CA = 0x110,
    V3D42_CT1CA = 0x114,
    V3D42_CT0QTS = 0x15c,
    V3D42_CT0QTS_ENABLE = 1 << 1,
    V3D42_CT0QBA = 0x160,
    V3D42_CT1QBA = 0x164,
    V3D42_CT0QEA = 0x168, /* starts the binning list */
    V3D42_CT1QEA = 0x16c, /* starts the render list */
    V3D42_CT0QMA = 0x170,
    V3D42_CT0QMS = 0x174,
    V3D42_BPCA = 0x300,
    V3D42_BPCS = 0x304,
    V3D42_BPOA = 0x308,
    V3D42_BPOS = 0x30c,
    V3D42_CSD_STATUS = 0x900,
    V3D42_CSD_CFG0 = 0x904, /* starts the dispatch; CFG1..CFG6 follow. 0x930 from V3D 7.1 on */
};

/* ---- access: the caller's own way to its registers ---- */
struct v3d42 {
    void *ctx;
    uint32_t (*rd)(void *ctx, enum v3d42_block block, uint32_t offset);
    void (*wr)(void *ctx, enum v3d42_block block, uint32_t offset, uint32_t value);
    void (*delay_us)(void *ctx, uint32_t us);
};

static inline uint32_t v3d42_rd(const struct v3d42 *g, enum v3d42_block block, uint32_t offset) {
    return g->rd(g->ctx, block, offset);
}
static inline void v3d42_wr(const struct v3d42 *g, enum v3d42_block block, uint32_t offset, uint32_t value) {
    g->wr(g->ctx, block, offset, value);
}
/* until (register & mask) == value; 0 after limit_us */
static inline int v3d42_wait(const struct v3d42 *g, enum v3d42_block block, uint32_t offset, uint32_t mask,
                             uint32_t value, uint32_t limit_us) {
    for (;; --limit_us) {
        if ((v3d42_rd(g, block, offset) & mask) == value) return 1;
        if (!limit_us) return 0;
        g->delay_us(g->ctx, 1);
    }
}

/* ---- power: bcm2835_asb_power_on/off for GRAFX_V3D. The V3D clock must be running, and keeps running ----
 * Do not touch the hub or the core while the block is off: the bus answers with an abort. */
static inline int v3d42_bridge(const struct v3d42 *g, uint32_t ctrl, int open) {
    const uint32_t old = v3d42_rd(g, V3D42_ASB, ctrl) & ~(uint32_t)V3D42_ASB_STOP;
    v3d42_wr(g, V3D42_ASB, ctrl, V3D42_PASSWORD | old | (open ? 0u : (uint32_t)V3D42_ASB_STOP));
    return v3d42_wait(g, V3D42_ASB, ctrl, V3D42_ASB_ACK, open ? 0u : (uint32_t)V3D42_ASB_ACK, 100);
}
static inline void v3d42_reset_line(const struct v3d42 *g, int released) {
    const uint32_t old = v3d42_rd(g, V3D42_PM, V3D42_PM_GRAFX) & ~(uint32_t)V3D42_PM_V3DRSTN;
    v3d42_wr(g, V3D42_PM, V3D42_PM_GRAFX, V3D42_PASSWORD | old | (released ? (uint32_t)V3D42_PM_V3DRSTN : 0u));
}
static inline int v3d42_power_on(const struct v3d42 *g) {
    if (v3d42_rd(g, V3D42_ASB, V3D42_ASB_ID) != V3D42_ASB_ID_VALUE) return 0;
    g->delay_us(g->ctx, 1); /* 32 clocks, for the reset to arrive everywhere */
    v3d42_reset_line(g, 1);
    g->delay_us(g->ctx, 1);
    if (v3d42_bridge(g, V3D42_ASB_M_CTRL, 1)) {
        if (v3d42_bridge(g, V3D42_ASB_S_CTRL, 1)) return 1;
        (void)v3d42_bridge(g, V3D42_ASB_M_CTRL, 0);
    }
    v3d42_reset_line(g, 0);
    return 0;
}
static inline int v3d42_power_off(const struct v3d42 *g) {
    if (!v3d42_bridge(g, V3D42_ASB_S_CTRL, 0)) return 0;
    if (!v3d42_bridge(g, V3D42_ASB_M_CTRL, 0)) {
        (void)v3d42_bridge(g, V3D42_ASB_S_CTRL, 1);
        return 0;
    }
    v3d42_reset_line(g, 0);
    return 1;
}
/* Linux resets the BCM2711's V3D by turning the domain off and on. Registers and TLB are lost. */
static inline int v3d42_reset(const struct v3d42 *g) {
    return v3d42_power_off(g) && v3d42_power_on(g);
}

/* ---- identity ---- */
struct v3d42_ident {
    uint32_t hub[4], core[3];
    uint32_t version, revision; /* 42, and 14 on the Raspberry Pi 4 */
    uint32_t cores, slices, qpus, vpm_bytes;
};
static inline int v3d42_identify(const struct v3d42 *g, struct v3d42_ident *id) {
    for (uint32_t i = 0; i < 4; ++i)
        id->hub[i] = v3d42_rd(g, V3D42_HUB, V3D42_HUB_IDENT0 + 4 * i);
    for (uint32_t i = 0; i < 3; ++i)
        id->core[i] = v3d42_rd(g, V3D42_CORE, V3D42_CORE_IDENT0 + 4 * i);
    id->version = (id->hub[1] & 15) * 10 + (id->hub[1] >> 4 & 15);
    id->revision = id->hub[3] >> 8 & 255;
    id->cores = id->hub[1] >> 8 & 15;
    id->slices = id->core[1] >> 4 & 15;
    id->qpus = id->slices * (id->core[1] >> 8 & 15);
    id->vpm_bytes = (id->core[1] >> 28 & 15) * 8192;
    return id->hub[0] == V3D42_HUB_IDENT0_VALUE && id->version == 42;
}

/* ---- MMU ---- */
/* table: 4 MiB; scratch: a page that takes what goes to unmapped addresses. After every power-on. */
static inline int v3d42_flush_mmu(const struct v3d42 *g) {
    v3d42_wr(g, V3D42_HUB, V3D42_MMUC_CONTROL, V3D42_MMUC_FLUSH | V3D42_MMUC_ENABLE);
    if (!v3d42_wait(g, V3D42_HUB, V3D42_MMUC_CONTROL, V3D42_MMUC_FLUSHING, 0, 1000)) return 0;
    v3d42_wr(g, V3D42_HUB, V3D42_MMU_CTL, v3d42_rd(g, V3D42_HUB, V3D42_MMU_CTL) | V3D42_MMU_TLB_CLEAR);
    return v3d42_wait(g, V3D42_HUB, V3D42_MMU_CTL, V3D42_MMU_TLB_CLEARING, 0, 1000);
}
static inline int v3d42_start_mmu(const struct v3d42 *g, uint64_t table, uint64_t scratch) {
    v3d42_wr(g, V3D42_CORE, V3D42_L2TFLSTA, 0);
    v3d42_wr(g, V3D42_CORE, V3D42_L2TFLEND, ~0u);
    v3d42_wr(g, V3D42_HUB, V3D42_MMU_PT_PA_BASE, (uint32_t)(table >> 12));
    v3d42_wr(g, V3D42_HUB, V3D42_MMU_CTL,
             V3D42_MMU_ENABLE | V3D42_MMU_PTI_ENABLE | V3D42_MMU_PTI_ABORT | V3D42_MMU_PTI_INT |
                 V3D42_MMU_WRV_ABORT | V3D42_MMU_WRV_INT | V3D42_MMU_CAP_ABORT | V3D42_MMU_CAP_INT);
    v3d42_wr(g, V3D42_HUB, V3D42_MMU_ILLEGAL_ADDR, (uint32_t)(scratch >> 12) | V3D42_MMU_ILLEGAL_ENABLE);
    v3d42_wr(g, V3D42_HUB, V3D42_MMUC_CONTROL, V3D42_MMUC_ENABLE);
    return v3d42_flush_mmu(g);
}

/* ---- caches (v3d_invalidate_caches, v3d_clean_caches) ---- */
static inline void v3d42_invalidate_caches(const struct v3d42 *g) {
    v3d42_wr(g, V3D42_CORE, V3D42_L2TCACTL, V3D42_L2T_FLUSH);
    v3d42_wr(g, V3D42_CORE, V3D42_SLCACTL, 0x0f0f0f0fu);
}
static inline int v3d42_clean_caches(const struct v3d42 *g) {
    v3d42_wr(g, V3D42_CORE, V3D42_L2TCACTL, V3D42_L2T_TMU_WRITE);
    if (!v3d42_wait(g, V3D42_CORE, V3D42_L2TCACTL, V3D42_L2T_TMU_WRITE, 0, 100000)) return 0;
    v3d42_wr(g, V3D42_CORE, V3D42_L2TCACTL, V3D42_L2T_FLUSH | V3D42_L2T_CLEAN);
    return v3d42_wait(g, V3D42_CORE, V3D42_L2TCACTL, V3D42_L2T_FLUSH, 0, 100000);
}

/* ---- jobs: start one, then wait for its interrupt status bit (masked or not, the status is set) ---- */
struct v3d42_tfu {
    uint32_t icfg, iia, iis, ica, iua, ioa, ios, coef[4];
};
static inline void v3d42_start_tfu(const struct v3d42 *g, const struct v3d42_tfu *job) {
    v3d42_wr(g, V3D42_HUB, V3D42_TFU_IIA, job->iia);
    v3d42_wr(g, V3D42_HUB, V3D42_TFU_IIS, job->iis);
    v3d42_wr(g, V3D42_HUB, V3D42_TFU_ICA, job->ica);
    v3d42_wr(g, V3D42_HUB, V3D42_TFU_IUA, job->iua);
    v3d42_wr(g, V3D42_HUB, V3D42_TFU_IOA, job->ioa);
    v3d42_wr(g, V3D42_HUB, V3D42_TFU_IOS, job->ios);
    v3d42_wr(g, V3D42_HUB, V3D42_TFU_COEF0, job->coef[0]);
    if (job->coef[0] >> 31) /* use the coefficients */
        for (uint32_t i = 1; i < 4; ++i)
            v3d42_wr(g, V3D42_HUB, V3D42_TFU_COEF0 + 4 * i, job->coef[i]);
    v3d42_wr(g, V3D42_HUB, V3D42_TFU_ICFG, job->icfg | V3D42_TFU_ICFG_IOC);
}
static inline void v3d42_start_compute(const struct v3d42 *g, const uint32_t cfg[7]) {
    for (uint32_t i = 1; i < 7; ++i)
        v3d42_wr(g, V3D42_CORE, V3D42_CSD_CFG0 + 4 * i, cfg[i]);
    v3d42_wr(g, V3D42_CORE, V3D42_CSD_CFG0, cfg[0]);
}
/* tile memory and tile state as in struct drm_v3d_submit_cl */
static inline void v3d42_start_binning(const struct v3d42 *g, uint32_t start, uint32_t end, uint32_t tiles,
                                       uint32_t tiles_bytes, uint32_t state) {
    v3d42_wr(g, V3D42_CORE, V3D42_BPOS, 0); /* no overflow memory: an interrupt instead */
    v3d42_wr(g, V3D42_CORE, V3D42_CT0QMA, tiles);
    v3d42_wr(g, V3D42_CORE, V3D42_CT0QMS, tiles_bytes);
    v3d42_wr(g, V3D42_CORE, V3D42_CT0QTS, state | V3D42_CT0QTS_ENABLE);
    v3d42_wr(g, V3D42_CORE, V3D42_CT0QBA, start);
    v3d42_wr(g, V3D42_CORE, V3D42_CT0QEA, end);
}
static inline void v3d42_start_render(const struct v3d42 *g, uint32_t start, uint32_t end) {
    v3d42_wr(g, V3D42_CORE, V3D42_CT1QBA, start);
    v3d42_wr(g, V3D42_CORE, V3D42_CT1QEA, end);
}

/* ---- a render list that fills or copies a picture of 32-bit pixels, without a shader ----
 * V3D 7.1's TFU can write raster pictures, so Malum copies those with it. V3D 4.2's writes tiled ones only: a
 * copy is a render job here, loading each tile from one picture and storing it to the other. */
struct v3d42_picture {
    uint32_t target, target_pitch; /* GPU address and bytes per row of raster pictures */
    uint32_t source, source_pitch; /* source_pitch 0: fill with colour */
    uint32_t width, height;        /* up to 4096 */
    uint32_t colour;               /* as it is in memory */
    uint32_t tiles;                /* memory for tile lists, 128 bytes a tile. Nothing was binned, so nothing
                                    * reads them, but the list has to name some */
};
enum {
    V3D42_LIST_RENDER = 64, /* the tile's own list comes first */
    V3D42_LIST_BYTES = 1024,
    V3D42_MAX_SIDE = 4096,
    V3D42_MAX_PITCH = (1 << 20) - 1,
};

struct v3d42_writer {
    uint8_t *at;
};
static inline void v3d42_u8(struct v3d42_writer *w, uint32_t v) {
    *w->at++ = (uint8_t)v;
}
static inline void v3d42_u16(struct v3d42_writer *w, uint32_t v) {
    v3d42_u8(w, v);
    v3d42_u8(w, v >> 8);
}
static inline void v3d42_u32(struct v3d42_writer *w, uint32_t v) {
    v3d42_u16(w, v);
    v3d42_u16(w, v >> 16);
}
/* LOAD (30) or STORE (29) TILE_BUFFER_GENERAL of render target 0, raster, RGBA8 */
static inline void v3d42_tile_access(struct v3d42_writer *w, uint32_t opcode, uint32_t address, uint32_t pitch,
                                     uint32_t height) {
    v3d42_u8(w, opcode);
    v3d42_u8(w, 0);        /* render target 0, V3D_MEMORY_FORMAT_RASTER */
    v3d42_u16(w, 27 << 4); /* V3D_OUTPUT_IMAGE_FORMAT_RGBA8 */
    v3d42_u8(w, pitch << 4);
    v3d42_u16(w, pitch >> 4);
    v3d42_u16(w, height);
    v3d42_u32(w, address);
}
/* one of the two tiles that must come before the first real one (GFXH-1742) */
static inline void v3d42_first_tile(struct v3d42_writer *w, int clear) {
    v3d42_u8(w, 124); /* TILE_COORDINATES 0, 0 */
    v3d42_u16(w, 0);
    v3d42_u8(w, 0);
    v3d42_u8(w, 26); /* END_OF_LOADS */
    v3d42_u8(w, 29); /* STORE_TILE_BUFFER_GENERAL: none */
    v3d42_u8(w, 8);
    for (int i = 0; i < 11; ++i)
        v3d42_u8(w, 0);
    if (clear) v3d42_u16(w, 25 | 3 << 8); /* CLEAR_TILE_BUFFERS: Z/S and all targets */
    v3d42_u8(w, 27);                      /* END_OF_TILE_MARKER */
}
/* Writes the lists for a picture into V3D42_LIST_BYTES at cpu, which the GPU sees at address gpu (64-byte
 * aligned). Returns the end of the render list, which starts at gpu + V3D42_LIST_RENDER, or 0. */
static inline uint32_t v3d42_picture_list(void *cpu, uint32_t gpu, const struct v3d42_picture *p) {
    uint8_t *const base = (uint8_t *)cpu;
    const int copy = p->source_pitch != 0;
    if (!p->width || !p->height || p->width > V3D42_MAX_SIDE || p->height > V3D42_MAX_SIDE) return 0;
    if (p->target_pitch < 4 * p->width || p->target_pitch > V3D42_MAX_PITCH || (p->target | p->target_pitch) & 3 || p->tiles & 4095)
        return 0;
    if (copy && (p->source_pitch < 4 * p->width || p->source_pitch > V3D42_MAX_PITCH ||
                 (p->source | p->source_pitch) & 3))
        return 0;

    struct v3d42_writer t = {base};
    v3d42_u8(&t, 125); /* TILE_COORDINATES_IMPLICIT */
    if (copy) v3d42_tile_access(&t, 30, p->source, p->source_pitch, p->height);
    v3d42_u8(&t, 26); /* END_OF_LOADS */
    v3d42_tile_access(&t, 29, p->target, p->target_pitch, p->height);
    v3d42_u16(&t, 25 | 3 << 8); /* CLEAR_TILE_BUFFERS */
    v3d42_u8(&t, 27);           /* END_OF_TILE_MARKER */
    v3d42_u8(&t, 18);           /* RETURN_FROM_SUB_LIST */
    const uint32_t tile_end = gpu + (uint32_t)(t.at - base);

    /* tiles of 64x64 (one target of 32 bits, one sample), supertiles so that there are at most 256 */
    const uint32_t columns = (p->width + 63) / 64, rows = (p->height + 63) / 64;
    uint32_t side_x = 1, side_y = 1, across, down;
    for (;;) {
        across = (columns + side_x - 1) / side_x;
        down = (rows + side_y - 1) / side_y;
        if (across * down <= 256) break;
        if (side_x < side_y) ++side_x;
        else ++side_y;
    }

    struct v3d42_writer w = {base + V3D42_LIST_RENDER};
    v3d42_u16(&w, 121); /* TILE_RENDERING_MODE_CFG_COMMON: one target, 32 bits per pixel at most */
    v3d42_u16(&w, p->width);
    v3d42_u16(&w, p->height);
    v3d42_u8(&w, 1 << 6); /* early Z off, depth 32F */
    v3d42_u16(&w, 0);
    v3d42_u16(&w, 121 | 3 << 8); /* .._CLEAR_COLORS_PART1 of target 0 */
    v3d42_u32(&w, p->colour);
    v3d42_u16(&w, 0);
    v3d42_u8(&w, 0);
    v3d42_u16(&w, 121 | (1 | (2 & 3) << 6) << 8); /* .._COLOR: target 0 V3D_INTERNAL_TYPE_8 (2), 32 bpp */
    v3d42_u16(&w, 2 >> 2);
    v3d42_u32(&w, 0);
    v3d42_u8(&w, 0);
    v3d42_u16(&w, 121 | 2 << 8); /* .._ZS_CLEAR_VALUES: 1.0, 0; ends the configuration */
    v3d42_u8(&w, 0);
    v3d42_u32(&w, 0x3f800000);
    v3d42_u16(&w, 0);
    v3d42_u16(&w, 126 | (1 << 2 | 1) << 8); /* TILE_LIST_INITIAL_BLOCK_SIZE: chained, 128 bytes */
    v3d42_u8(&w, 123);                      /* MULTICORE_RENDERING_TILE_LIST_SET_BASE */
    v3d42_u32(&w, p->tiles);
    v3d42_u8(&w, 122); /* MULTICORE_RENDERING_SUPERTILE_CFG */
    v3d42_u8(&w, side_x - 1);
    v3d42_u8(&w, side_y - 1);
    v3d42_u8(&w, across);
    v3d42_u8(&w, down);
    v3d42_u8(&w, columns);
    v3d42_u16(&w, columns >> 8 | rows << 4);
    v3d42_u8(&w, 0); /* one set of tile lists */
    v3d42_first_tile(&w, 1);
    v3d42_first_tile(&w, 0);
    v3d42_u8(&w, 19); /* FLUSH_VCD_CACHE */
    v3d42_u8(&w, 20); /* START_ADDRESS_OF_GENERIC_TILE_LIST */
    v3d42_u32(&w, gpu);
    v3d42_u32(&w, tile_end);
    for (uint32_t y = 0; y < down; ++y) {
        for (uint32_t x = 0; x < across; ++x) {
            v3d42_u8(&w, 23); /* SUPERTILE_COORDINATES */
            v3d42_u8(&w, x);
            v3d42_u8(&w, y);
        }
    }
    v3d42_u8(&w, 13); /* END_OF_RENDERING */
    return gpu + (uint32_t)(w.at - base);
}
