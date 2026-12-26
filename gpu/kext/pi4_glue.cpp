/* What Malum's V3D driver (malum_v3d_service.cpp, v3d71_hw.cpp) takes from the rest of Malum's Pi 5 drivers, for the
 * Pi 4 under this project's monitor (el2/). Built by gpu/kext/build.sh into the kernel's stub area.
 *
 * mbox:    the V3D clock, through the monitor's call 0x77770009 (the firmware's mailbox is the monitor's).
 * display: the Pi 5's own display driver is not here; el1/display.c shows the screen. Every display function
 *          answers "not available", so the Metal plug-in renders into ordinary IOSurfaces and WindowServer swaps them
 *          through the display it already has.
 * entry:   gpu_before_find_bsd_root() replaces bsd_init's call of IOFindBSDRoot: the GPU starts there, once, then the
 *          kernel goes on as before. Without a V3D (QEMU) init() fails and nothing is published. */
#include "display_bcm2712.hpp"
#include "malum_v3d_service.hpp"
#include "v3d71_hw.hpp"
#include "vc_mailbox.hpp"
#include "vma2_kpi.hpp"

extern "C" void *memcpy(void *dst, const void *src, size_t n) {
    auto *d = static_cast<uint8_t *>(dst); auto *s = static_cast<const uint8_t *>(src);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}
extern "C" void *memset(void *dst, int c, size_t n) {
    auto *d = static_cast<volatile uint8_t *>(dst);
    for (size_t i = 0; i < n; ++i) d[i] = static_cast<uint8_t>(c);
    return dst;
}

/* Darwin's variadic calls take their arguments on the stack: x0 = format, x1 = arguments, x2 = how many (Malum's). */
__asm__(".text\n.balign 4\n.global malum_darwin_iolog_tramp\nmalum_darwin_iolog_tramp:\n"
        "  stp x29, x30, [sp, #-16]!\n  mov x29, sp\n  cbz x2, 2f\n  lsl x3, x2, #3\n  add x3, x3, #15\n  and x3, x3, #~15\n"
        "  sub sp, sp, x3\n  mov x4, #0\n1:\n  ldr x5, [x1, x4, lsl #3]\n  str x5, [sp, x4, lsl #3]\n  add x4, x4, #1\n"
        "  cmp x4, x2\n  b.lo 1b\n2:\n  bl kpi_IOLog\n  mov sp, x29\n  ldp x29, x30, [sp], #16\n  ret\n");

static uint32_t clock_call(uint32_t tag, uint32_t value) noexcept {
    register uint64_t x0 __asm__("x0") = 0x77770009ULL;
    register uint64_t x1 __asm__("x1") = tag;
    register uint64_t x2 __asm__("x2") = malum::mbox::kClkV3d;
    register uint64_t x3 __asm__("x3") = value;
    __asm__ volatile("hvc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0 == ~0ULL ? 0u : static_cast<uint32_t>(x0);
}

namespace malum::mbox {
bool set_clock_state(uint32_t clk_id, uint32_t state) noexcept {
    return clk_id == kClkV3d && clock_call(0x38001u, state ? 1u : 0u) == (state ? 1u : 0u);
}
uint32_t restore_v3d_clock() noexcept {                     /* the fastest the firmware allows; the rate it runs at */
    const uint32_t most = clock_call(0x30004u, 0u);
    if (most) (void)clock_call(0x38002u, most);
    return clock_call(0x30002u, 0u);
}
bool set_target_clocks(uint32_t, uint32_t, uint32_t *arm, uint32_t *v3d) noexcept {
    if (arm) *arm = 0u;
    if (v3d) *v3d = clock_call(0x30002u, 0u) / 1000000u;
    return false;
}
void query_telemetry(Telemetry &out) noexcept {
    out = Telemetry{};
    out.v3d_cur_hz = clock_call(0x30002u, 0u); out.v3d_meas_hz = clock_call(0x30047u, 0u); out.v3d_max_hz = clock_call(0x30004u, 0u);
}
} // namespace malum::mbox

namespace malum::display {
int32_t enable_dual_presentation(void *, uintptr_t) noexcept { return -1; }
bool owns_dual_presentation(void *, uintptr_t) noexcept { return false; }
void release_dual_presentation(uintptr_t) noexcept {}
uint32_t fb_snapshot(FramebufferDesc &out, uint32_t) noexcept { out = FramebufferDesc{}; return 0u; }
ScanoutStats scanout_stats(uint32_t) noexcept { return ScanoutStats{}; }
NoticeStats notice_stats() noexcept { return NoticeStats{}; }
SwapTimes swap_times() noexcept { return SwapTimes{}; }
ScanoutResult scanout_acquire(uintptr_t, uint64_t, ScanoutBuffer &out, uint32_t) noexcept { out = ScanoutBuffer{}; return ScanoutResult::kUnavailable; }
ScanoutResult scanout_flip(uintptr_t, uint32_t, uint32_t *frame) noexcept { if (frame) *frame = 0u; return ScanoutResult::kUnavailable; }
void scanout_release(uintptr_t) noexcept {}
uint32_t direct_display(void *, uintptr_t, uint32_t) noexcept { return 2u; }
ScanoutResult direct_acquire(void *, uintptr_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, ScanoutBuffer &out, bool &lost, uint32_t) noexcept {
    out = ScanoutBuffer{}; lost = false; return ScanoutResult::kUnavailable;
}
void direct_forget(uint32_t) noexcept {}
bool direct_finish(void *, uintptr_t, uint32_t, uint32_t, uint32_t, bool, uint64_t) noexcept { return false; }
void direct_job_done(uint64_t, bool) noexcept {}
IOMemoryDescriptor *retain_scanout_memory(uint32_t, uint32_t, bool &dram, uint64_t, size_t) noexcept { dram = false; return nullptr; }
} // namespace malum::display

extern "C" void *gpu_find_bsd_root_original(void *, void *, void *, void *); /* IOFindBSDRoot, from build.sh's linker script */
extern "C" void *gpu_before_find_bsd_root(void *a, void *b, void *c, void *d) {
    static bool started;
    if (!started) {
        started = true;
        const bool on = malum::v3d::init();
        const bool published = on && malum::v3d_svc::register_service();
        malum::klog("[gpu] V3D %s%s\n", on ? "online" : "not found: drawing stays on the CPU",
                    on ? (published ? ", MalumV3DAccelerator published" : ", accelerator FAILED") : "");
    }
    return gpu_find_bsd_root_original(a, b, c, d);
}
