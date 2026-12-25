/* Malum's whole kernel driver (v3d71_hw.cpp, built for V3D 4.2) on the model of the GPU, with the kernel's functions
 * played by this file. Usage: test_kext polling | interrupts | no-clock | wrong-chip */
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "v3d71_hw.hpp"
#include "malum_v3d_service.hpp"
#include "display_bcm2712.hpp"
#include "vc_mailbox.hpp"
#include "v3d_soc.hpp"
#include "v3d42_model.h"

using namespace malum;

#define CHECK(x)                                                                                              \
    do {                                                                                                      \
        if (!(x)) {                                                                                           \
            printf("%s:%d: %s\n", __FILE__, __LINE__, #x);                                                    \
            fflush(stdout);                                                                                   \
            _exit(1);                                                                                         \
        }                                                                                                     \
    } while (0)

/* ---- the machine ---- */
static v3d42_model model;
static std::recursive_mutex bus; /* the model is one thread's at a time */
static constexpr uint64_t kRam = 0x1a000000, kRamBytes = 0x10000000, kFirstBuffer = 0x1b000000;
static constexpr uintptr_t kMmio = uintptr_t{1} << 46; /* + physical address: nothing real is there */
static bool interrupts, relayed;

static bool is_mmio(uintptr_t p) { return (p >> 40) == (kMmio >> 40); }
uint32_t host_rd32(const volatile uint8_t *at) {
    const auto p = reinterpret_cast<uintptr_t>(at);
    if (!is_mmio(p)) return *reinterpret_cast<const volatile uint32_t *>(at);
    std::lock_guard hold(bus);
    return v3d42_model_read(&model, p - kMmio);
}
void host_wr32(volatile uint8_t *at, uint32_t value) {
    const auto p = reinterpret_cast<uintptr_t>(at);
    if (!is_mmio(p)) {
        *reinterpret_cast<volatile uint32_t *>(at) = value;
        return;
    }
    std::lock_guard hold(bus);
    v3d42_model_write(&model, p - kMmio, value);
}
void host_clean(const void *at, size_t bytes) {
    const auto offset = static_cast<uint64_t>(static_cast<const uint8_t *>(at) - model.cpu);
    CHECK(offset < model.size && bytes <= model.size - offset);
    std::lock_guard hold(bus);
    v3d42_model_clean(&model, model.base + offset, bytes);
}
void host_delay(uint32_t us) {
    if (us >= 1000) std::this_thread::sleep_for(std::chrono::microseconds(us));
}
int64_t host_hvc(uint64_t call, uint64_t intid, uint64_t on) {
    CHECK(call == 0x77770008 && intid == 106);
    if (!interrupts) return -1;
    relayed = on;
    return 0;
}

/* ---- the kernel ---- */
struct Descriptor {
    int references;
    uint64_t physical, bytes;
};
struct SimpleLock {
    std::mutex m;
};
struct Lock {
    std::mutex m;
    std::condition_variable_any changed;
};
static uint64_t next_buffer = kFirstBuffer;
static int live_descriptors;
static uint64_t nanoseconds() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000ull + t.tv_nsec;
}
static std::map<std::string, int> arguments;
static std::mutex sleepers;
static std::condition_variable woken;
static thread_local void *waiting_for;
static thread_local uint64_t wait_until;
static std::map<void *, uint64_t> wakes; /* events and how often they were signalled */
static thread_local uint64_t wakes_before;
static void (*handler)(OSObject *, void *, IOService *, int);
static bool handler_enabled;
static unsigned handled;

extern "C" {
void malum_darwin_iolog_tramp(const char *fmt, const uint64_t *a, size_t n) {
    uint64_t v[24] = {};
    CHECK(n <= 24);
    if (n) memcpy(v, a, n * sizeof *v);
#pragma clang diagnostic ignored "-Wformat-nonliteral"
#pragma clang diagnostic ignored "-Wformat-security"
    printf(fmt, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15],
           v[16], v[17], v[18], v[19], v[20], v[21], v[22], v[23]);
}
uintptr_t kpi_ml_io_map(uint64_t physical, uint64_t bytes) {
    /* memory is mapped uncached: straight to the DRAM */
    if (physical >= kRam && physical + bytes <= kFirstBuffer)
        return reinterpret_cast<uintptr_t>(model.dram + (physical - kRam));
    CHECK(physical >= 0xfe000000 || (physical & ~0xffffull) == 0xfec00000);
    return kMmio + physical;
}
void *kpi_IOMallocData(size_t size) { return malloc(size); }
void kpi_bzero(void *at, size_t bytes) { memset(at, 0, bytes); }
IOLock *kpi_IOLockAlloc() { return reinterpret_cast<IOLock *>(new Lock); }
void kpi_IOLockLock(IOLock *l) { reinterpret_cast<Lock *>(l)->m.lock(); }
void kpi_IOLockUnlock(IOLock *l) { reinterpret_cast<Lock *>(l)->m.unlock(); }
int kpi_IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, uint32_t) {
    auto &lock = *reinterpret_cast<Lock *>(l);
    (void)event; /* a wake-up reaches every sleeper of the lock: callers look at their condition again */
    if (!deadline) lock.changed.wait(lock.m);
    else if (nanoseconds() >= deadline ||
             lock.changed.wait_for(lock.m, std::chrono::nanoseconds(deadline - nanoseconds())) ==
                 std::cv_status::timeout)
        return kThreadTimedOut;
    return kThreadAwakened;
}
int kpi_IOLockSleep(IOLock *l, void *event, uint32_t type) { return kpi_IOLockSleepDeadline(l, event, 0, type); }
void kpi_IOLockWakeup(IOLock *l, void *, bool) { reinterpret_cast<Lock *>(l)->changed.notify_all(); }
IOSimpleLock *kpi_IOSimpleLockAlloc() { return reinterpret_cast<IOSimpleLock *>(new SimpleLock); }
void kpi_IOSimpleLockLock(IOSimpleLock *l) { reinterpret_cast<SimpleLock *>(l)->m.lock(); }
void kpi_IOSimpleLockUnlock(IOSimpleLock *l) { reinterpret_cast<SimpleLock *>(l)->m.unlock(); }
bool kpi_ml_set_interrupts_enabled(bool) { return true; }
int kpi_assert_wait_deadline(void *event, uint32_t, uint64_t deadline) {
    std::lock_guard hold(sleepers);
    waiting_for = event;
    wait_until = deadline;
    wakes_before = wakes[event];
    return kThreadWaiting;
}
int kpi_thread_block(void (*)(void *, int)) {
    std::unique_lock hold(sleepers);
    CHECK(waiting_for);
    const uint64_t now = nanoseconds();
    const bool awake = woken.wait_for(hold, std::chrono::nanoseconds(wait_until > now ? wait_until - now : 0),
                                      [] { return wakes[waiting_for] != wakes_before; });
    waiting_for = nullptr;
    return awake ? kThreadAwakened : kThreadTimedOut;
}
int kpi_thread_wakeup_prim(void *event, bool, int) {
    std::lock_guard hold(sleepers);
    ++wakes[event];
    woken.notify_all();
    return 0;
}
void *kpi_IOCreateThread(IOThreadFunc run, void *arg) {
    std::thread([=] { run(arg); }).detach();
    return &handler;
}
int kpi_PE_parse_boot_argn(const char *name, void *value, int) {
    const auto found = arguments.find(name);
    if (found == arguments.end()) return 0;
    *static_cast<int *>(value) = found->second;
    return 1;
}
void kpi_clock_get_uptime(uint64_t *t) { *t = nanoseconds(); }
void kpi_absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void kpi_nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }

IOBufferMemoryDescriptor *kpi_IOBufferMemoryDescriptor_withOptions(IOOptionBits, size_t bytes, size_t alignment) {
    const uint64_t whole = (bytes + alignment - 1) & ~(uint64_t)(alignment - 1);
    if (next_buffer + whole > kRam + kRamBytes) return nullptr;
    auto *d = new Descriptor{1, next_buffer, whole};
    next_buffer += whole;
    ++live_descriptors;
    /* what the last owner left, in the DRAM and not in the cache */
    std::lock_guard hold(bus);
    const uint64_t offset = d->physical - kRam;
    memset(model.cpu + offset, 0xa5, whole);
    memset(model.dram + offset, 0xa5, whole);
    memset(model.synced + offset, 0xa5, whole);
    return reinterpret_cast<IOBufferMemoryDescriptor *>(d);
}
void *kpi_IOBufferMemoryDescriptor_getBytesNoCopy(IOBufferMemoryDescriptor *d) {
    return model.cpu + (reinterpret_cast<Descriptor *>(d)->physical - kRam);
}
IOReturn kpi_IOGeneralMemoryDescriptor_prepare(IOMemoryDescriptor *, IODirection) { return kIOReturnSuccess; }
IOReturn kpi_IOGeneralMemoryDescriptor_complete(IOMemoryDescriptor *, IODirection) { return kIOReturnSuccess; }
addr64_t kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(IOMemoryDescriptor *self, IOByteCount offset,
                                                          IOByteCount *bytes, IOOptionBits) {
    const auto *d = reinterpret_cast<Descriptor *>(self);
    if (offset >= d->bytes) return *bytes = 0;
    *bytes = 16384 - offset % 16384;
    return d->physical + offset;
}
IOByteCount kpi_IOMemoryDescriptor_getLength(const IOMemoryDescriptor *d) {
    return reinterpret_cast<const Descriptor *>(d)->bytes;
}
void kpi_OSObject_retain(const OSObject *) {}
void kpi_OSObject_release(const OSObject *o) {
    auto *d = const_cast<Descriptor *>(reinterpret_cast<const Descriptor *>(o));
    if (!--d->references) {
        --live_descriptors;
        delete d;
    }
}

IORegistryEntry *kpi_IOBSDRegistryEntryForDeviceTree(const char *path) {
    CHECK(!strcmp(path, "/arm-io/v3d"));
    static Descriptor node{1 << 30, 0, 0};
    return interrupts ? reinterpret_cast<IORegistryEntry *>(&node) : nullptr;
}
const OSObject *kpi_OSMetaClassBase_metaCast(const OSObject *o, const char *) { return o; }
IOReturn kpi_IOService_registerInterrupt(IOService *, int source, OSObject *,
                                         void (*run)(OSObject *, void *, IOService *, int), void *) {
    CHECK(source == 0 && !handler); /* the node has one interrupt */
    handler = run;
    return kIOReturnSuccess;
}
IOReturn kpi_IOService_enableInterrupt(IOService *, int source) {
    CHECK(source == 0);
    handler_enabled = true;
    return kIOReturnSuccess;
}
IOReturn kpi_IOService_disableInterrupt(IOService *, int source) {
    CHECK(source == 0);
    handler_enabled = false;
    return kIOReturnSuccess;
}

}
/* no screen and no surfaces here */
#define ABSENT(type, name, ...) \
    extern "C" type name(__VA_ARGS__) { printf("unexpected call of %s\n", #name); _exit(1); }
ABSENT(IOMemoryMap *, kpi_IOMemoryDescriptor_map, IOMemoryDescriptor *, IOOptionBits)
ABSENT(uintptr_t, kpi_IOMemoryMap_getVirtualAddress, IOMemoryMap *)
ABSENT(IOSurface *, kpi_IOSurfaceRoot_lookupSurface, IOSurfaceRoot *, uint32_t, task_t)
ABSENT(IOMemoryDescriptor *, kpi_IOSurface_getMemoryDescriptor, const IOSurface *)
ABSENT(uint32_t, kpi_IOSurface_getWidth, const IOSurface *)
ABSENT(uint32_t, kpi_IOSurface_getHeight, const IOSurface *)
ABSENT(uint32_t, kpi_IOSurface_getBytesPerRow, const IOSurface *)
ABSENT(uint32_t, kpi_IOSurface_getPixelFormat, const IOSurface *)
ABSENT(OSDictionary *, kpi_IOService_serviceMatching, const char *, OSDictionary *)
ABSENT(IOService *, kpi_IOService_copyMatchingService, OSDictionary *)

namespace malum::mbox {
uint32_t restore_v3d_clock() noexcept { return 500000000u; }
void query_telemetry(Telemetry &out) noexcept {
    out = {};
    out.v3d_cur_hz = out.v3d_max_hz = 500000000u;
}
bool set_clock_state(uint32_t, uint32_t) noexcept { return true; }
} // namespace malum::mbox
namespace malum::display {
void direct_job_done(uint64_t, bool) noexcept {}
IOMemoryDescriptor *retain_scanout_memory(uint32_t, uint32_t, bool &, uint64_t, size_t) noexcept { return nullptr; }
} // namespace malum::display
namespace malum::v3d_svc {
void charge_client(uintptr_t, uint64_t) noexcept {}
bool can_access_scanout() noexcept { return true; }
} // namespace malum::v3d_svc

/* ---- the tests ---- */
static constexpr uintptr_t kClient = 0x1000, kOther = 0x2000;

struct Buffer {
    v3d::BoCreateResult bo;
    uint32_t *cpu;
    explicit Buffer(size_t bytes) {
        CHECK(v3d::create_bo(bytes, kClient, bo));
        /* where a client's mapping of it leads */
        auto *memory = v3d::retain_bo_memory(bo.handle, kClient);
        CHECK(memory);
        cpu = reinterpret_cast<uint32_t *>(model.cpu + (reinterpret_cast<Descriptor *>(memory)->physical - kRam));
    }
    void sync() { CHECK(v3d::cache_sync_bo(bo.handle, kClient)); }
};

static MalumTfuJob copy(const Buffer &from, const Buffer &to, uint32_t w, uint32_t h, uint32_t from_row,
                        uint32_t to_row) {
    MalumTfuJob job{};
    job.icfg = 101u << 16;
    job.iia = from.bo.gpu_va;
    job.iis = from_row;
    job.ioa = to.bo.gpu_va;
    job.ioc = to_row << 16;
    job.ios = h << 16 | w;
    return job;
}

static void raster_copies() {
    static const struct {
        uint32_t w, h, from, to;
    } shapes[] = {{1920, 1080, 1920, 2048}, {1, 1, 16, 16}, {65, 63, 80, 65}, {64, 10000, 64, 64}, {4096, 17, 4096, 4096}};
    for (const auto &s : shapes) {
        Buffer a(size_t{4} * s.from * s.h), b(size_t{4} * s.to * s.h);
        for (uint32_t i = 0; i < s.from * s.h; ++i)
            a.cpu[i] = i * 2654435761u;
        memset(b.cpu, 0x11, size_t{4} * s.to * s.h);
        a.sync();
        b.sync();
        uint64_t us = 0;
        CHECK(v3d::submit_tfu(copy(a, b, s.w, s.h, s.from, s.to), kClient, &us));
        b.sync();
        for (uint32_t y = 0; y < s.h; ++y)
            for (uint32_t x = 0; x < s.to; ++x)
                CHECK(b.cpu[y * s.to + x] == (x < s.w ? a.cpu[y * s.from + x] : 0x11111111u));
        CHECK(v3d::destroy_bo(a.bo.handle, kClient) && v3d::destroy_bo(b.bo.handle, kClient));
    }
}

/* a job as the Metal driver sends it: binned (nothing), rendered (a fill), then read */
struct Scene {
    Buffer target{64 * 64 * 4 * 4}, tiles{1 << 20}, lists{4096};
    MalumQueuedCl job{};
    explicit Scene(uint32_t colour, uint32_t address = 0) {
        const v3d42_picture fill{address ? address : target.bo.gpu_va, 512, 0, 0, 128, 128, colour, tiles.bo.gpu_va};
        const uint32_t list = lists.bo.gpu_va;
        const uint32_t end = v3d42_picture_list(lists.cpu, list, &fill);
        CHECK(end);
        auto *bin = reinterpret_cast<uint8_t *>(lists.cpu) + 2048;
        bin[0] = 4; /* FLUSH */
        job.cl = {list + 2048, list + 2049, list + V3D42_LIST_RENDER, end, tiles.bo.gpu_va, 1 << 19, tiles.bo.gpu_va + (1 << 19)};
        job.flags = v3d::kV2FlagCacheSync;
        job.bo_count = 3;
        job.bo_handles[0] = target.bo.handle;
        job.bo_handles[1] = tiles.bo.handle;
        job.bo_handles[2] = lists.bo.handle;
    }
    bool run() {
        uint64_t number = 0;
        CHECK(v3d::submit_cl_v2(job, kClient, &number) == v3d::V2Result::kOk);
        v3d::QueueStatus status;
        CHECK(v3d::wait_seqno(number, 20000000, status));
        v3d::query_queue(status, number, kClient);
        return status.last_failed != number;
    }
    bool shows(uint32_t colour) const {
        for (unsigned i = 0; i < 128 * 128; ++i)
            if (target.cpu[i] != colour) return false;
        return true;
    }
};

static void dispatch(uint32_t groups, uint32_t batches) {
    Buffer program(4096);
    program.sync();
    MalumQueuedCsd job{};
    job.csd.cfg[0] = groups << 16;
    job.csd.cfg[1] = job.csd.cfg[2] = 1 << 16;
    job.csd.cfg[4] = batches - 1;
    job.csd.cfg[5] = program.bo.gpu_va | 4;
    job.csd.cfg[6] = program.bo.gpu_va;
    job.bo_count = 1;
    job.bo_handles[0] = program.bo.handle;
    uint64_t number = 0;
    CHECK(v3d::submit_csd_v2(job, kClient, &number) == v3d::V2Result::kOk);
    v3d::QueueStatus status;
    CHECK(v3d::wait_seqno(number, 20000000, status) && status.last_failed != number);
    CHECK(!memcmp(model.last_dispatch, job.csd.cfg, sizeof job.csd.cfg));
}

int main(int count, char **args) {
    const std::string mode = count > 1 ? args[1] : "polling";
    setvbuf(stdout, nullptr, _IOLBF, 0);
    v3d42_model_init(&model, kRam, kRamBytes);
    memset(model.dram, 0xff, kFirstBuffer - kRam); /* the firmware's leftovers: the driver has to clear its table */
    interrupts = model.late = mode == "interrupts";
    model.clock_off = mode == "no-clock";
    model.wrong_chip = mode == "wrong-chip";
    if (interrupts) arguments["pi5_v3d_irq_spin"] = 0;
    if (interrupts)
        std::thread([] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::microseconds(500));
                bus.lock();
                v3d42_model_finish(&model); /* what was started up to half a millisecond ago */
                const bool line = v3d42_model_irq(&model);
                bus.unlock();
                if (line && relayed && handler_enabled) {
                    ++handled;
                    handler(nullptr, nullptr, nullptr, 0);
                }
            }
        }).detach();

    const bool started = v3d::init();
    if (model.clock_off || model.wrong_chip) {
        CHECK(!started && !v3d::is_online() && !model.errors);
        printf("driver, %s: gives up\n", mode.c_str());
        _exit(0);
    }
    CHECK(started && v3d::is_online());
    v3d::DeviceInfo info;
    for (int i = 0; i < 1000; ++i) { /* its own tests run in a thread */
        v3d::query_info(info);
        if (info.self_test_pass && info.csd_jobs >= 9) break;
        host_delay(10000);
    }
    CHECK(info.ver == 42 && info.total_qpus == 8 && info.self_test_pass);
    /* The arithmetic test runs, and rightly calls the result impossible: the model has no QPUs, so no time passes. */
    CHECK(info.csd_jobs == 9 && model.dispatches == 9 && !info.csd_self_test_pass);

    raster_copies();
    {
        Scene scene(0xff3366cc);
        CHECK(scene.run() && scene.shows(0xff3366cc));
        MalumQueuedTfu job{};
        Buffer to(1 << 20);
        job.tfu = copy(scene.target, to, 128, 128, 128, 256);
        job.flags = v3d::kV2FlagCacheSync;
        job.bo_count = 2;
        job.bo_handles[0] = scene.target.bo.handle;
        job.bo_handles[1] = to.bo.handle;
        uint64_t number = 0;
        CHECK(v3d::submit_tfu_v2(job, kClient, &number) == v3d::V2Result::kOk);
        v3d::QueueStatus status;
        CHECK(v3d::wait_seqno(number, 20000000, status) && status.last_failed != number);
        for (unsigned i = 0; i < 128 * 128; ++i)
            CHECK(to.cpu[i / 128 * 256 + i % 128] == 0xff3366cc);
        /* raster to UIF is still the TFU's */
        const unsigned before = model.transfers;
        MalumTfuJob tile{};
        tile.icfg = 4u << 9; /* raster, TEXTURE_DATA_FORMAT_RGBA8 */
        tile.iia = scene.target.bo.gpu_va;
        tile.iis = 128;
        tile.ioa = to.bo.gpu_va | 6u << 3; /* UIF, no XOR */
        tile.ios = 128 << 16 | 128;
        CHECK(v3d::submit_tfu(tile, kClient, nullptr) && model.transfers == before + 1);
        CHECK(!v3d::submit_tfu(job.tfu, kOther, nullptr)); /* not its buffers */
    }
    dispatch(7, 3);
    {
        Scene scene(0xff00ff00);
        model.out_of_tiles = 1;
        CHECK(scene.run() && scene.shows(0xff00ff00));
        CHECK(!model.out_of_tiles);

        const unsigned resets = model.resets;
        model.hang = 1;
        CHECK(!scene.run() && model.resets > resets);
        memset(scene.target.cpu, 0, 128 * 128 * 4);
        CHECK(scene.run() && scene.shows(0xff00ff00));

        model.hang = 1;
        Buffer from(65536), to(65536);
        CHECK(!v3d::submit_tfu(copy(from, to, 128, 128, 128, 128), kClient, nullptr));
        CHECK(v3d::submit_tfu(copy(from, to, 128, 128, 128, 128), kClient, nullptr));
    }
    const unsigned faults = model.faults;
    {
        Scene lost(0xffffffff, 0xf0000000); /* renders where nothing is mapped */
        (void)lost.run();
        CHECK(model.faults > faults);
        Scene good(0xff123456);
        CHECK(good.run() && good.shows(0xff123456));
    }
    v3d::PerfStats stats;
    v3d::query_perf_stats(stats);
    v3d::quiesce_owner(kClient);
    v3d::release_owner(kClient);
    if (interrupts) CHECK(handled && stats.core_irqs);
    std::lock_guard hold(bus);
    CHECK(!model.errors);
    printf("driver, %s: %u renders, %u binnings, %u transfers, %u dispatches, %u resets, %u faults, %u interrupts\n",
           mode.c_str(), model.renders, model.binnings, model.transfers, model.dispatches, model.resets, model.faults,
           handled);
    fflush(stdout);
    _exit(0);
}
