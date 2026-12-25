/* The GPU test as a program for the Raspberry Pi 4: the monitor (el2/) starts it instead of macOS. It writes to the
 * screen, the serial port and LOG.TXT on the USB stick. */
#include "mon.h"
#include "v3dtest.h"

void board_save_log(void);
u32 board_clock(u32 tag, u32 clock, u32 value);
extern const u32 scene_start[], scene_end[];

static const u64 base[] = {V3D42_HUB_PA, V3D42_CORE_PA, V3D42_PM_PA, V3D42_ASB_PA};
static u32 rd(void *c, enum v3d42_block block, u32 offset) {
    const u32 v = MMIO(base[block] + offset);
    __asm__ volatile("dsb sy");
    return v;
}
static void wr(void *c, enum v3d42_block block, u32 offset, u32 v) {
    __asm__ volatile("dsb sy");
    MMIO(base[block] + offset) = v;
    __asm__ volatile("dsb sy");
}
static u64 microseconds(void) { ISB(); return RD(cntpct_el0) / (RD(cntfrq_el0) / 1000000); }
static void delay(void *c, u32 us) {
    const u64 from = microseconds();
    while (microseconds() - from <= us) __asm__ volatile("yield");
}
static u8 *memory(u64 address) { return (u8 *)address; }
static void clean(u64 a, u64 bytes) {
    const u64 end = a + bytes;
    for (a &= ~63ULL; a < end; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a));
    __asm__ volatile("dsb sy");
}

void gpu_test(void) {
    LOG("\n[gpu] graphics test: macOS is not started\n[gpu] clock:");
    logkv("was", board_clock(0x30002, V3D42_CLOCK, 0));
    const u32 most = board_clock(0x30004, V3D42_CLOCK, 0);
    logkv("max", most);
    logkv("on", board_clock(0x38001, V3D42_CLOCK, 1));
    if (most) logkv("set", board_clock(0x38002, V3D42_CLOCK, most));
    LOG("\n");
    const struct v3dtest test = {
        .gpu = {0, rd, wr, delay}, .memory = memory, .clean = clean, .microseconds = microseconds, .say = puts_, .number = logkv,
        .safe = board_save_log, .screen = fb_base, .screen_width = fb_base ? fb_w : 0, .screen_height = fb_h, .screen_pitch = fb_pitch,
        .scene = scene_start, .scene_words = (u32)(scene_end - scene_start), .loop_us = 15000000,
    };
    v3dtest_run(&test);
}
