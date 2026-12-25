/* A disk for macOS: a virtio block device on a virtual PCIe bus, backed by the second partition of the USB stick.
 * Apple's own drivers (AppleVirtualPlatformPCIE, AppleVirtIO) find and use it. Requests are served at once, in the notify
 * trap; completion is an MSI on an interrupt number the real GIC does not have. */
#include "mon.h"
#define QMAX 128
#define BAR_SIZE 0x8000u
typedef struct { u64 addr; u32 len; u16 flags, next; } Desc;
static u8 cfg[2][256], wmask[2][256];                                        /* 0: host bridge, 1: disk */
static struct { u32 dfsel, gfsel, status, msixcfg, qsel, isr; u64 gf; } dev;
static struct { u32 size, vec, on; u64 desc, avail, used; u16 last; } vq;
static u32 msix[2][4], present; static u64 sectors, reads, writes, failed;
static void put(int d, u32 o, u32 v, u32 n, u32 w) { for (u32 i = 0; i < n; i++) { cfg[d][o + i] = v >> 8 * i; wmask[d][o + i] = w >> 8 * i; } }

void vdisk_init(void) {
    sectors = usb_disk(); present = sectors != 0; if (!present) return;
    put(0, 0, 0x1a05106b, 4, 0); put(0, 8, 0x06000000, 4, 0); put(0, 4, 0, 2, 0x0547);
    put(1, 0, 0x10421af4, 4, 0); put(1, 4, 0x00100000, 4, 0x0547); put(1, 8, 0x01000001, 4, 0); put(1, 0x10, 0, 4, ~(BAR_SIZE - 1));
    put(1, 0x2c, 0x00021af4, 4, 0); put(1, 0x34, 0x40, 1, 0); put(1, 0x3c, 0, 1, 0xff);
    static const u16 at[4] = {0, 0x3000, 0x1000, 0x2000};                    /* common, notify, ISR, device */
    for (u32 t = 1; t <= 4; t++) {
        u32 o = 0x40 + 0x14 * (t - 1);
        put(1, o, 0x09 | (t < 4 ? o + 0x14 : 0x98) << 8 | (t == 2 ? 20 : 16) << 16 | t << 24, 4, 0); put(1, o + 8, at[t - 1], 4, 0); put(1, o + 12, t == 1 ? 0x38 : 0x100, 4, 0);
    }
    put(1, 0x98, 0x11 | 1 << 16, 4, 0xc0000000); put(1, 0x9c, 0x4000, 4, 0); put(1, 0xa0, 0x5000, 4, 0);     /* MSI-X: two vectors */
    msix[0][3] = msix[1][3] = 1; vq.size = QMAX;
    LOG("[mon] disk"); logkv("sectors", sectors); LOG("\n");
}
static u32 rd_cfg(int d, u32 o, u32 n) { u32 v = 0; for (u32 i = 0; i < n; i++) v |= (u32)cfg[d][o + i] << 8 * i; return v; }

static int ram(u64 a, u64 n) { return a >= GUEST_PA && n <= GUEST_SIZE && a - GUEST_PA <= GUEST_SIZE - n; }
static void interrupt(u32 vec) {
    dev.isr |= 1;
    if (vec > 1 || !(cfg[1][0x9b] & 0x80) || cfg[1][0x9b] & 0x40 || msix[vec][3] & 1) return;
    gic_msi(msix[vec][2]);
}
static u32 request(u32 head) {                                               /* returns bytes written to memory */
    u64 table = vq.desc, sector = 0; u32 i = head, n = 0, type = ~0u, size = vq.size, out = 0; u8 status = 0;
    for (u32 left = 1024; left; left--) {
        if (i >= size || !ram(table + 16 * i, 16)) return out;
        Desc d = ((Desc *)table)[i];
        if (d.flags & 4) { if (table != vq.desc || !ram(d.addr, d.len)) return out; table = d.addr; size = d.len / 16; i = 0; continue; }
        if (!ram(d.addr, d.len)) return out;
        int last = !(d.flags & 1);
        if (n++ == 0) { if (d.len < 16) return out; type = *(u32 *)d.addr; sector = *(u64 *)(d.addr + 8); }
        else if (last) { if (!(d.flags & 2) || !d.len) return out; *(u8 *)(d.addr + d.len - 1) = status; return out + 1; }
        else if (type <= 1) {
            u32 s = d.len / 512; int wr = type == 1;
            if (status || d.len & 511 || wr == !!(d.flags & 2) || sector > sectors || s > sectors - sector || !usb_rw(wr, sector, d.addr, s)) { status = 1; if (failed++ < 20) { LOG("[mon] disk error"); logkv("write", wr); logkv("sector", sector); logkv("n", s); LOG("\n"); } }
            else if (wr) writes += s; else { reads += s; out += d.len; }
            sector += s;
        } else if (type == 8 && d.flags & 2) { static const char id[20] = "malum-pi4"; for (u32 k = 0; k < d.len && k < 20; k++) ((u8 *)d.addr)[k] = id[k]; out += d.len; }
        else status = 2;
        if (type == 4 && !usb_flush()) status = 1;
        i = d.next;
    }
    return out;
}
static void notify(void) {
    if (!vq.on || !ram(vq.desc, 16 * vq.size) || !ram(vq.avail, 6 + 2 * vq.size) || !ram(vq.used, 6 + 8 * vq.size)) return;
    volatile u16 *av = (u16 *)vq.avail, *us = (u16 *)vq.used; int any = 0;
    for (;;) {
        __asm__ volatile("dmb ish"); if (vq.last == av[1]) break;
        u32 head = av[2 + vq.last % vq.size], len = request(head); vq.last++;
        volatile u32 *e = (u32 *)(vq.used + 4) + 2 * (us[1] % vq.size); e[0] = head; e[1] = len;
        __asm__ volatile("dmb ish"); us[1]++; any = 1;
    }
    if (any && !(av[0] & 1)) interrupt(vq.vec);
}
static void reset(void) { dev.dfsel = dev.gfsel = dev.status = dev.qsel = dev.isr = 0; dev.gf = 0; dev.msixcfg = 0xffff; vq.on = vq.last = 0; vq.size = QMAX; vq.vec = 0xffff; vq.desc = vq.avail = vq.used = 0; }
static void half(u64 *r, u32 o, u32 n, u64 v) { if (n == 8) *r = v; else { u32 s = (o & 4) * 8; *r = (*r & ~(0xffffffffULL << s)) | (v & 0xffffffff) << s; } }

static u64 bar(u32 o, int wr, u32 n, u64 v) {
    static const u64 feat = 1ULL << 32 | 1 << 28 | 1 << 9 | 1 << 6 | 1 << 2 | 1 << 1;                  /* version 1, indirect, flush, block size, limits */
    if (o < 0x1000) {
        int q = dev.qsel == 0;
        if (wr) switch (o) {
            case 0x00: dev.dfsel = v; break;
            case 0x08: dev.gfsel = v; break;
            case 0x0c: if (dev.gfsel < 2) half(&dev.gf, dev.gfsel * 4, 4, v); break;
            case 0x10: dev.msixcfg = v; break;
            case 0x14: if (!v) reset(); else { if (v & 8 && dev.gf & ~feat) v &= ~8u; dev.status = v; } break;
            case 0x16: dev.qsel = v; break;
            case 0x18: if (q && v && v <= QMAX && !(v & (v - 1))) vq.size = v; break;
            case 0x1a: if (q) vq.vec = v; break;
            case 0x1c: if (q) { vq.on = v & 1; vq.last = 0; } break;
            case 0x20: case 0x24: if (q) half(&vq.desc, o, n, v); break;
            case 0x28: case 0x2c: if (q) half(&vq.avail, o, n, v); break;
            case 0x30: case 0x34: if (q) half(&vq.used, o, n, v); break;
        } else switch (o) {
            case 0x00: return dev.dfsel; case 0x04: return dev.dfsel < 2 ? (u32)(feat >> 32 * dev.dfsel) : 0;
            case 0x08: return dev.gfsel; case 0x0c: return dev.gfsel < 2 ? (u32)(dev.gf >> 32 * dev.gfsel) : 0;
            case 0x10: return n == 4 ? dev.msixcfg | 1 << 16 : dev.msixcfg; case 0x12: return 1; case 0x14: return n == 4 ? dev.status | dev.qsel << 16 : dev.status; case 0x15: return 0; case 0x16: return dev.qsel;
            case 0x18: return q ? vq.size : 0; case 0x1a: return q ? vq.vec : 0xffff; case 0x1c: return q ? vq.on : 0; case 0x1e: return 0;
            case 0x20: return q ? vq.desc : 0; case 0x24: return q ? vq.desc >> 32 : 0; case 0x28: return q ? vq.avail : 0; case 0x2c: return q ? vq.avail >> 32 : 0;
            case 0x30: return q ? vq.used : 0; case 0x34: return q ? vq.used >> 32 : 0;
        }
        return 0;
    }
    if (o < 0x2000) { u32 r = dev.isr; if (!wr) dev.isr = 0; return r; }
    if (o < 0x3000) {
        static u8 c[64]; *(u64 *)c = sectors; *(u32 *)(c + 8) = 0x100000; *(u32 *)(c + 12) = 126; *(u32 *)(c + 20) = 512;
        u64 r = 0; for (u32 i = 0; i < n && o - 0x2000 + i < 64; i++) r |= (u64)c[o - 0x2000 + i] << 8 * i;
        return r;
    }
    if (o < 0x4000) { if (wr) notify(); return 0; }
    if (o < 0x4020) { u32 *e = &msix[(o - 0x4000) / 16][(o & 15) / 4]; if (wr) { e[0] = v; if (n == 8 && (o & 7) == 0) e[1] = v >> 32; return 0; } return n == 8 && (o & 7) == 0 ? e[0] | (u64)e[1] << 32 : e[0]; }
    return 0;
}
int vdisk_mmio(u64 ipa, int wr, u32 n, u64 *v) {
    if (ipa - ECAM_PA < 0x10000000) {
        u32 a = ipa - ECAM_PA, d = a >> 12, o = a & 0xfff;                   /* bus, device, function */
        int k = d == 0 ? 0 : d == 1 << 3 ? 1 : -1;
        if (!present || k < 0) { if (!wr) *v = ~0ULL >> (64 - 8 * n); return 1; }
        if (o + n > 256) { if (!wr) *v = 0; return 1; }
        if (!wr) *v = rd_cfg(k, o, n); else for (u32 i = 0; i < n; i++) cfg[k][o + i] = (cfg[k][o + i] & ~wmask[k][o + i]) | (*v >> 8 * i & wmask[k][o + i]);
        return 1;
    }
    u32 b = rd_cfg(1, 0x10, 4);
    if (present && b && cfg[1][4] & 2 && ipa - b < BAR_SIZE) { u64 r = bar(ipa - b, wr, n, *v); if (!wr) *v = r; return 1; }
    return 0;
}
/* Every second. macOS drops a message that arrives while it has the interrupt paused, and then waits for it forever.
 * Nothing tells us it was dropped, so repeat it while no new request comes; one too many only makes the driver look. */
void vdisk_tick(void) {
    static u16 seen; static u32 again;
    if (!present || !vq.on || !ram(vq.avail, 2) || seen != vq.last) { seen = vq.last; again = 0; return; }
    if (vq.last && again < 3) { again++; if (!(*(volatile u16 *)vq.avail & 1)) interrupt(vq.vec); }
}
void vdisk_status(void) { if (present) { logkv("disk read", reads); logkv("written", writes); logkv("errors", failed); } }
/* What a stuck disk looks like: seen, answered and used positions, and where its interrupt is. */
void vdisk_debug(void) {
    if (!present) return;
    LOG("\n[mon] disk"); vdisk_status(); logkv("on", vq.on); logkv("status", dev.status); logkv("features", dev.gf); logkv("last", vq.last); logkv("vec", vq.vec); logkv("cmd", cfg[1][4]); logkv("bar", rd_cfg(1, 0x10, 4)); logkv("msix", cfg[1][0x9b]); logkv("masked", msix[0][3] | msix[1][3] << 4); logkv("irq", msix[0][2]); logkv("isr", dev.isr);
    if (vq.on && ram(vq.avail, 6) && ram(vq.used, 6)) { logkv("avail", ((u16 *)vq.avail)[1]); logkv("noirq", ((u16 *)vq.avail)[0]); logkv("used", ((u16 *)vq.used)[1]); }
    gic_debug(); LOG("\n");
}
