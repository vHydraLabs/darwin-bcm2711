/* The boot test (boot/v3dtest.c) on the model of the GPU: usage test_boot scene.bin. The model runs no shaders, so of the
 * recorded scene only the texture unit's copy can come out right here; that the others are found wrong is a test too. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../boot/scene.h"
#include "../boot/v3dtest.h"
#include "v3d42_model.h"

static struct v3d42_model model;
static const uint64_t RAM = 0x1a000000, SIZE = 0x08000000, SCREEN = 0x1e000000;
static uint64_t now;
static unsigned saves;
static char said[1 << 16];
static size_t length;

static const uint64_t base[] = {V3D42_HUB_PA, V3D42_CORE_PA, V3D42_PM_PA, V3D42_ASB_PA};
static uint32_t rd(void *c, enum v3d42_block b, uint32_t o) { return v3d42_model_read(&model, base[b] + o); }
static void wr(void *c, enum v3d42_block b, uint32_t o, uint32_t v) { v3d42_model_write(&model, base[b] + o, v); }
static void delay(void *c, uint32_t us) { now += us; }
static uint8_t *memory(uint64_t a) {
    assert(a >= RAM && a < RAM + SIZE);
    return model.cpu + (a - RAM);
}
static void clean(uint64_t a, uint64_t n) { v3d42_model_clean(&model, a, n); }
static uint64_t microseconds(void) { return now += 100; }
static void say(const char *text) {
    const size_t n = strlen(text);
    assert(length + n < sizeof said);
    memcpy(said + length, text, n + 1);
    length += n;
}
static void number(const char *name, uint64_t v) {
    char t[64];
    snprintf(t, sizeof t, " %s=0x%llx", name, (unsigned long long)v);
    say(t);
}
static void safe(void) { ++saves; }

static struct v3dtest test = {.gpu = {NULL, rd, wr, delay}, .memory = memory, .clean = clean, .microseconds = microseconds,
                              .say = say, .number = number, .safe = safe, .screen = SCREEN, .screen_width = 1920,
                              .screen_height = 1080, .screen_pitch = 7680, .loop_us = 1000};
static int run(void) {
    length = 0;
    v3d42_model_free(&model);
    v3d42_model_init(&model, RAM, SIZE);
    memset(model.dram, 0x5a, SIZE);
    memset(model.cpu, 0x5a, SIZE);
    memset(model.synced, 0x5a, SIZE);
    return 0;
}

int main(int count, char **args) {
    FILE *f = fopen(args[1], "rb");
    assert(count == 2 && f);
    uint32_t *scene = malloc(1 << 20), *quiet = malloc(1 << 20);
    const uint32_t words = (uint32_t)fread(scene, 4, 1 << 18, f);
    fclose(f);
    assert(words > 100 && scene[0] == SCENE_MAGIC);
    test.scene = scene;
    test.scene_words = words;

    run();
    const int failed = v3dtest_run(&test);
    fputs(said, stdout);
    fflush(stdout);
    /* 2 computations, 4 of the drawings: the background and black bar are right without shaders, the rest is not */
    assert(failed == 6 && !model.errors && !model.faults && model.dispatches == 2 && model.binnings == 1 && model.transfers == 1);
    assert(strstr(said, "ok      texture unit's copy") && strstr(said, "ok      drawing: background") && strstr(said, "RESULT: some tests FAILED"));
    v3d42_model_clean(&model, SCREEN, 7680 * 1080);
    uint32_t *screen = (uint32_t *)memory(SCREEN);
    assert(screen[1079 * 1920 + 1900] == 0xff182030 && screen[539 * 1920 + 1900] == 0x5a5a5a5a && screen[1079 * 1920 + 900] == 0x5a5a5a5a);

    /* the same without the checks, and with three of the moving pictures */
    uint32_t n = 0, shown = 0;
    quiet[n++] = SCENE_MAGIC;
    for (uint32_t i = 1; i < words && shown < 4;) {
        const uint32_t op = scene[i], *a = scene + i + 1;
        const uint32_t size = 1 + (op == SCENE_TEST ? 1 + a[0] : op == SCENE_WRITE || op == SCENE_EXPECT ? 2 + a[1] : op == SCENE_CSD || op == SCENE_TFU || op == SCENE_CL ? 7
                                   : op == SCENE_PIXEL ? 3 : op == SCENE_SHOW ? 4 : 0);
        if (op != SCENE_EXPECT && op != SCENE_PIXEL) memcpy(quiet + n, scene + i, 4 * size), n += size;
        i += size;
        shown += op == SCENE_SHOW;
    }
    quiet[n++] = SCENE_END;
    test.scene = quiet;
    test.scene_words = n;
    run();
    assert(v3dtest_run(&test) == 0 && !model.errors && !model.faults && strstr(said, "ALL TESTS PASSED") && !model.on);
    fputs(strstr(said, "[gpu] pictures"), stdout);
    test.loop_us = 20000; /* around the loop at least once */
    run();
    assert(v3dtest_run(&test) == 0 && !model.errors && model.binnings > 6);

    /* what can go wrong */
    test.loop_us = 1000;
    for (unsigned hang = 1; hang < 6; ++hang) {
        run();
        model.hang = hang;
        assert(v3dtest_run(&test) > 0 && !model.errors && model.resets >= hang);
        assert(strstr(said, "a job does not end") && strstr(said, "RESULT: some tests FAILED"));
    }
    run();
    model.clock_off = true;
    assert(v3dtest_run(&test) == 1 && !model.errors);
    run();
    model.wrong_chip = true;
    assert(v3dtest_run(&test) == 1 && !model.errors);
    test.screen_width = test.screen_height = 0;
    run();
    assert(v3dtest_run(&test) == 0 && !model.errors);
    assert(saves);
    puts("the boot test finds what works and what does not, and ends every time");
}
