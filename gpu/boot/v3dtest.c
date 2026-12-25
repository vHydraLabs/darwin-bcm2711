#include "v3dtest.h"
#include "scene.h"

static const struct v3dtest *T;
static const struct v3d42 *G;
static uint32_t passed, failed, wrong; /* wrong: checks of the current test */
static const char *current;

static uint32_t core(uint32_t reg) { return v3d42_rd(G, V3D42_CORE, reg); }
static uint32_t hub(uint32_t reg) { return v3d42_rd(G, V3D42_HUB, reg); }

static void finish(void) {
    if (!current) return;
    T->say(wrong ? "[gpu] FAILED  " : "[gpu] ok      ");
    T->say(current);
    if (wrong) T->number("wrong", wrong);
    T->say("\n");
    ++*(wrong ? &failed : &passed);
    current = 0;
}
static void begin(const char *name) {
    finish();
    current = name;
    wrong = 0;
}
/* the first of a test's wrong values */
static void check(uint64_t address, uint32_t is, uint32_t want, int good) {
    if (good || wrong++ >= 3) return;
    T->say("[gpu]         ");
    T->number("at", address);
    T->number("is", is);
    T->number("wanted", want);
    T->say("\n");
}

static void state(void) {
    static const struct {
        const char *name;
        uint32_t reg;
    } show[] = {{"int", V3D42_INT_STS}, {"ct0cs", V3D42_CT0CS}, {"ct0ca", V3D42_CT0CA}, {"ct0ea", V3D42_CT0EA},
                {"ct1cs", V3D42_CT1CS}, {"ct1ca", V3D42_CT1CA}, {"ct1ea", V3D42_CT1EA}, {"bpca", V3D42_BPCA}, {"bpcs", V3D42_BPCS},
                {"csd", V3D42_CSD_STATUS}, {"fdbgo", 0xf04}, {"fdbgb", 0xf08}, {"fdbgr", 0xf0c}, {"fdbgs", 0xf10}, {"errstat", 0xf20}};
    T->say("[gpu]         ");
    for (unsigned i = 0; i < sizeof show / sizeof *show; ++i) {
        if (i == 7) T->say("\n[gpu]         ");
        T->number(show[i].name, core(show[i].reg));
    }
    T->say("\n[gpu]         ");
    T->number("hub int", hub(V3D42_INT_STS));
    T->number("mmu", hub(V3D42_MMU_CTL));
    T->number("fault address >> 3", hub(V3D42_MMU_VIO_ADDR));
    T->number("by", hub(V3D42_MMU_VIO_ID));
    T->number("tfu", hub(V3D42_TFU_CS));
    T->say("\n");
}
static int start(void) {
    if (!v3d42_start_mmu(G, V3DTEST_TABLE, V3DTEST_SCRATCH)) return 0;
    /* polled: no interrupt leaves the block */
    v3d42_wr(G, V3D42_CORE, V3D42_INT_MSK_SET, ~0u);
    v3d42_wr(G, V3D42_HUB, V3D42_INT_MSK_SET, ~0u);
    v3d42_wr(G, V3D42_CORE, V3D42_INT_CLR, ~0u);
    v3d42_wr(G, V3D42_HUB, V3D42_INT_CLR, ~0u);
    return 1;
}
static uint64_t took;
/* wait for the job just started; when it does not end or touches memory it should not, say so and reset */
static int job(enum v3d42_block block, uint32_t bit, uint64_t since) {
    const uint64_t limit = 500000;
    int done = 0, late = 0;
    uint32_t bad = 0;
    for (;;) {
        done = (v3d42_rd(G, block, V3D42_INT_STS) & bit) != 0;
        bad = hub(V3D42_INT_STS) & V3D42_HUB_INT_MMU;
        took = T->microseconds() - since;
        if (done || bad || late) break;
        late = took > limit; /* and look once more */
    }
    if (done && !bad) {
        v3d42_wr(G, block, V3D42_INT_CLR, bit);
        if (v3d42_clean_caches(G)) return 1;
    }
    T->say(bad ? "[gpu]         a job used memory that is not mapped\n" : done ? "[gpu]         the caches do not finish\n"
                                                                             : "[gpu]         a job does not end\n");
    ++wrong;
    state();
    if (!v3d42_reset(G) || !start()) {
        T->say("[gpu] the reset does not work: stopping here\n");
        return -1;
    }
    return 0;
}
static int render(uint32_t from, uint32_t to) {
    v3d42_invalidate_caches(G);
    const uint64_t since = T->microseconds();
    v3d42_start_render(G, from, to);
    return job(V3D42_CORE, V3D42_INT_FRDONE, since);
}
static int picture(const struct v3d42_picture *p) {
    const uint32_t end = v3d42_picture_list(T->memory(V3DTEST_LISTS), V3DTEST_LISTS, p);
    if (!end) {
        ++wrong;
        return 0;
    }
    T->clean(V3DTEST_LISTS, V3D42_LIST_BYTES);
    return render(V3DTEST_LISTS + V3D42_LIST_RENDER, end);
}

static void map(uint64_t from, uint64_t to) {
    volatile uint32_t *table = (volatile uint32_t *)T->memory(V3DTEST_TABLE);
    for (uint64_t page = from >> 12; page < (to + 4095) >> 12; ++page)
        table[page] = (uint32_t)page | V3D42_PTE_VALID | V3D42_PTE_WRITE;
}

enum { W = 200, H = 120, ROW = W + 9 };
static uint32_t pattern(uint32_t i) { return i * 2654435761u ^ 0x5a5a1234u; }
/* a picture of W x H at an offset, with every word around it known */
static int fill_or_copy(int copy) {
    uint32_t *from = (uint32_t *)T->memory(V3DTEST_FROM), *to = (uint32_t *)T->memory(V3DTEST_TO);
    const uint32_t words = ROW * H + 1024;
    for (uint32_t i = 0; i < words; ++i) from[i] = pattern(i), to[i] = ~pattern(i);
    T->clean(V3DTEST_FROM, 4 * words);
    T->clean(V3DTEST_TO, 4 * words);
    const struct v3d42_picture p = {.target = V3DTEST_TO + 64, .target_pitch = 4 * ROW, .source = V3DTEST_FROM,
                                    .source_pitch = copy ? 4 * ROW : 0, .width = W, .height = H, .colour = 0xff336699,
                                    .tiles = V3DTEST_TILES};
    const int r = picture(&p);
    if (r <= 0) return r;
    T->clean(V3DTEST_TO, 4 * words);
    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t j = i - 16, in = i >= 16 && j % ROW < W && j / ROW < H;
        const uint32_t want = !in ? ~pattern(i) : copy ? pattern(j) : 0xff336699;
        check(V3DTEST_TO + 4 * i, to[i], want, to[i] == want);
    }
    return 1;
}

static uint32_t apart(uint32_t a, uint32_t b) {
    uint32_t most = 0;
    for (int s = 0; s < 24; s += 8) {
        const uint32_t x = a >> s & 255, y = b >> s & 255, d = x > y ? x - y : y - x;
        if (d > most) most = d;
    }
    return most;
}
/* the picture on the screen, in the lower right corner; the GPU copies it */
static int show(const uint32_t *a) {
    uint32_t w = a[1], h = a[2];
    if (!T->screen_width) return 1;
    if (w > T->screen_width) w = T->screen_width;
    if (h > T->screen_height) h = T->screen_height;
    const uint32_t x = (T->screen_width - w) / 32 * 16 * 2, y = T->screen_height - h; /* 128 bytes, as the memory likes it */
    const struct v3d42_picture p = {.target = (uint32_t)T->screen + y * T->screen_pitch + 4 * x, .target_pitch = T->screen_pitch,
                                    .source = a[0], .source_pitch = a[3], .width = w, .height = h, .tiles = V3DTEST_TILES};
    return picture(&p);
}

/* 0: the GPU is lost */
static int scene(void) {
    const uint32_t *w = T->scene, *const end = w + T->scene_words, *loop = 0;
    uint32_t frames = 0;
    uint64_t busy = 0, since = 0;
    if (T->scene_words < 2 || *w++ != SCENE_MAGIC) return 1;
    for (uint64_t i = 0; i < SCENE_MEMORY_BYTES; i += 8) *(uint64_t *)(T->memory(SCENE_MEMORY) + i) = 0;
    T->clean(SCENE_MEMORY, SCENE_MEMORY_BYTES);
    while (w < end) {
        int r = 1;
        switch (*w++) {
        case SCENE_TEST:
            begin((const char *)(w + 1));
            w += 1 + w[0];
            break;
        case SCENE_WRITE: {
            uint32_t *to = (uint32_t *)T->memory(w[0]);
            for (uint32_t i = 0; i < w[1]; ++i) to[i] = w[2 + i];
            T->clean(w[0], 4 * w[1]);
            w += 2 + w[1];
            break;
        }
        case SCENE_CSD:
            v3d42_invalidate_caches(G);
            since = T->microseconds();
            v3d42_start_compute(G, w);
            r = job(V3D42_CORE, V3D42_INT_CSDDONE, since);
            w += 7;
            break;
        case SCENE_TFU: {
            const struct v3d42_tfu copy = {w[0], w[1], w[2], w[3], w[4], w[5], w[6], {0}};
            since = T->microseconds();
            v3d42_start_tfu(G, &copy);
            r = job(V3D42_HUB, V3D42_HUB_INT_TFUC, since);
            w += 7;
            break;
        }
        case SCENE_CL:
            v3d42_invalidate_caches(G);
            since = T->microseconds();
            v3d42_start_binning(G, w[0], w[1], w[4], w[5], w[6]);
            r = job(V3D42_CORE, V3D42_INT_FLDONE, since);
            busy += took;
            if (r > 0) {
                r = render(w[2], w[3]);
                busy += took;
            }
            w += 7;
            break;
        case SCENE_EXPECT: {
            const uint32_t *is = (uint32_t *)T->memory(w[0]);
            T->clean(w[0], 4 * w[1]);
            for (uint32_t i = 0; i < w[1]; ++i) check(w[0] + 4 * i, is[i], w[2 + i], is[i] == w[2 + i]);
            w += 2 + w[1];
            break;
        }
        case SCENE_PIXEL:
            T->clean(w[0], 4);
            check(w[0], *(uint32_t *)T->memory(w[0]), w[1], apart(*(uint32_t *)T->memory(w[0]), w[1]) <= w[2]);
            w += 3;
            break;
        case SCENE_SHOW:
            r = show(w);
            w += 4;
            ++frames;
            break;
        case SCENE_LOOP:
            finish();
            T->say("[gpu] the first picture took");
            T->number("us", busy);
            T->say("\n");
            if (failed) return 1; /* what is on the screen now says more than something moving */
            T->safe();
            begin("moving picture");
            loop = w;
            frames = 0;
            busy = 0;
            since = T->microseconds();
            break;
        case SCENE_END:
            if (!loop) return 1;
            w = loop;
            break;
        default:
            T->say("[gpu] the recording is damaged\n");
            ++wrong;
            return 1;
        }
        if (r < 0) return 0;
        if (loop) {
            static uint64_t began;
            if (w == loop && !frames) began = T->microseconds();
            const uint64_t all = T->microseconds() - began;
            if (wrong || (all > T->loop_us && frames)) {
                T->say("[gpu]");
                T->number("pictures", frames);
                T->number("in us", all);
                T->number("busy us", busy);
                T->say("\n");
                return 1;
            }
        }
    }
    return 1;
}

int v3dtest_run(const struct v3dtest *t) {
    T = t;
    G = &t->gpu;
    passed = failed = wrong = 0;
    current = 0;
    T->say("[gpu] V3D test. If this is the last line, reading the power controller stopped the machine\n");
    T->safe();
    const uint32_t bridge = v3d42_rd(G, V3D42_ASB, V3D42_ASB_ID);
    T->say("[gpu] before:");
    T->number("bridge", bridge);
    if (bridge != V3D42_ASB_ID_VALUE) {
        T->say(" - there is no Raspberry Pi 4 graphics processor here\n");
        return -1;
    }
    const uint32_t line = v3d42_rd(G, V3D42_PM, V3D42_PM_GRAFX);
    T->number("reset", line);
    T->number("master", v3d42_rd(G, V3D42_ASB, V3D42_ASB_M_CTRL));
    T->number("slave", v3d42_rd(G, V3D42_ASB, V3D42_ASB_S_CTRL));
    T->say("\n");

    begin("power on");
    if (line & V3D42_PM_V3DRSTN) (void)v3d42_power_off(G);
    if (!v3d42_power_on(G)) {
        ++wrong;
        T->number("master", v3d42_rd(G, V3D42_ASB, V3D42_ASB_M_CTRL));
        T->number("slave", v3d42_rd(G, V3D42_ASB, V3D42_ASB_S_CTRL));
        T->say("\n");
        finish();
        return 1;
    }
    begin("identity");
    struct v3d42_ident id;
    const int known = v3d42_identify(G, &id);
    T->say("[gpu]");
    T->number("version", id.version);
    T->number("revision", id.revision);
    T->number("cores", id.cores);
    T->number("slices", id.slices);
    T->number("qpus", id.qpus);
    T->number("vpm", id.vpm_bytes);
    for (int i = 0; i < 4; ++i) T->number("hub", id.hub[i]);
    for (int i = 0; i < 3; ++i) T->number("core", id.core[i]);
    T->say("\n");
    if (!known) {
        ++wrong;
        finish();
        return 1;
    }

    begin("MMU");
    for (uint32_t i = 0; i < 4 << 20; i += 8) *(uint64_t *)(T->memory(V3DTEST_TABLE) + i) = 0;
    map(V3DTEST_LISTS, V3DTEST_END);
    if (T->screen_width) map(T->screen, T->screen + (uint64_t)T->screen_pitch * T->screen_height);
    T->clean(V3DTEST_TABLE, 4 << 20);
    if (!start()) {
        ++wrong;
        state();
        finish();
        return 1;
    }
    int r = 1;
    for (int copy = 0; copy < 2 && r >= 0; ++copy) {
        begin(copy ? "copy a picture (render list, no shader)" : "fill a picture (render list, no shader)");
        r = fill_or_copy(copy);
        if (r > 0) {
            T->say("[gpu]");
            T->number("us", took);
            T->say("\n");
        }
    }
    if (r >= 0) {
        finish();
        T->safe();
        r = scene();
    } else r = 0;
    finish();
    if (r) (void)v3d42_power_off(G);
    T->say(failed ? "[gpu] RESULT: some tests FAILED\n" : "[gpu] RESULT: ALL TESTS PASSED\n");
    T->say("[gpu]");
    T->number("passed", passed);
    T->number("failed", failed);
    T->say("\n");
    return (int)failed;
}
