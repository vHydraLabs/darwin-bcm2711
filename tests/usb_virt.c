/* Runs el2/usb.c on QEMU's "virt" machine against its xHCI controller, hub and storage: tests/usb_virt.sh */
#define USB_TEST
#include "../el2/mon.h"
#undef USB_PA
#define USB_PA 0x44000000ULL
#include "../el2/usb.c"
volatile u32 probing;
#define PL 0x09000000ULL
void putch(char c) { MMIO(PL) = c; } void puts_(const char *s) { while (*s) putch(*s++); }
void hex(u64 v) { puts_("0x"); for (int i = 28; i >= 0; i -= 4) putch("0123456789abcdef"[v >> i & 15]); }
void logkv(const char *k, u64 v) { putch(' '); puts_(k); putch('='); hex(v); }
void test_main(void) {
    u64 bar = 0x10000000; int found = 0;
    for (u32 dev = 1; dev < 8 && !found; dev++) { u64 c = 0x3f000000ULL + (dev << 15); if (MMIO(c + 8) >> 8 != 0x0c0330) continue;
        MMIO(c + 0x10) = (u32)bar; MMIO(c + 0x14) = 0; MMIO(c + 4) = 6; found = 1; }
    u8 *log = (u8 *)0x48000000; u32 n = LOGLEN; for (u32 i = 0; i < n; i++) log[i] = i % 61 == 60 ? '\n' : 'a' + (i / 61 + i) % 26;
    int ok = found && usb_start(bar) && usb_write(log, n) && usb_write(log, n);
    puts_(ok ? "RESULT ok\n" : "RESULT failed: "); if (!ok) { puts_(step ? step : "?"); puts_("\n"); }
    register u64 x0 __asm__("x0") = 0x84000008; __asm__ volatile("hvc #0" ::"r"(x0)); for (;;);
}
__asm__(".section .text.boot,\"ax\"\n.global _start\n_start: ldr x0, =0x47000000\nmov sp, x0\nbl test_main\n");
