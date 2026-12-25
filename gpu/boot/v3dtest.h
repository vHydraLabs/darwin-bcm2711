/* A test of the Raspberry Pi 4's V3D 4.2 for a program without an operating system: power, identity, MMU, a fill, a copy,
 * then the recorded scene (scene.h) with compute, texture and drawing. Every wait is bounded; everything found is said. */
#pragma once
#include "../v3d42/v3d42.h"

struct v3dtest {
    struct v3d42 gpu;
    uint8_t *(*memory)(uint64_t address);          /* the CPU's view of physical memory */
    void (*clean)(uint64_t address, uint64_t bytes); /* clean and invalidate the CPU's cache lines there */
    uint64_t (*microseconds)(void);
    void (*say)(const char *text);
    void (*number)(const char *name, uint64_t value); /* " name=0x.." */
    void (*safe)(void);                            /* before something that may stop the machine: keep the log */
    /* a screen of 32-bit pixels; width 0: none */
    uint64_t screen;
    uint32_t screen_width, screen_height, screen_pitch;
    const uint32_t *scene;
    uint32_t scene_words;
    uint32_t loop_us; /* how long to move the picture */
};
enum {
    V3DTEST_TABLE = 0x1a000000, /* the page table, 4 MiB */
    V3DTEST_SCRATCH = 0x1a400000,
    V3DTEST_LISTS = 0x1a401000,
    V3DTEST_TILES = 0x1a402000, /* named by lists without geometry, never read */
    V3DTEST_FROM = 0x1a500000,
    V3DTEST_TO = 0x1a600000,
    V3DTEST_END = 0x1d000000, /* past the scene's memory */
};
/* the number of failed tests; -1 when there is no V3D 4.2 to test */
int v3dtest_run(const struct v3dtest *t);
