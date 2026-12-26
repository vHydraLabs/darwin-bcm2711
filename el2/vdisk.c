/* macOS's devices on a virtual PCIe bus, all virtio: a block device backed by the second partition of the USB stick
 * (PCI device 1), and a keyboard and a mouse fed by the USB ones (devices 2 and 3, vinput.c).
 * Apple's own drivers (AppleVirtualPlatformPCIE, AppleVirtIO) find and use them. Requests are served at once, in the
 * notify trap; completion is an MSI on an interrupt number the real GIC does not have. */
#include "mon.h"
#include "virtio.h"
#define QMAX 128
#define BAR_SIZE 0x8000u
typedef struct { u64 addr; u32 len; u16 flags, next; } Desc;
typedef struct {
    u8 cfg[256], wmask[256];
    u32 dfsel, gfsel, status, msixcfg, qsel, isr, nq, nvec, on, pend; u64 gf, feat;
    Vq q[2]; u32 msix[3][4];
} Vdev;
static u8 host[2][256];                                                      /* the host bridge: contents, writable bits */
static Vdev vd[NVDEV];                                                       /* VD_DISK, VD_KEYBOARD, VD_MOUSE: PCI devices 1, 2, 3 */
static u64 sectors, reads, writes, failed;
static void put(u8 *c, u8 *w, u32 o, u32 v, u32 n, u32 m) { for (u32 i = 0; i < n; i++) { c[o + i] = v >> 8 * i; w[o + i] = m >> 8 * i; } }
static void make(u32 k, u32 type, u32 class, u32 nq, u32 nvec, u64 feat) {
    Vdev *d = &vd[k]; u8 *c = d->cfg, *w = d->wmask;
    put(c, w, 0, (0x1040 + type) << 16 | 0x1af4, 4, 0); put(c, w, 4, 0x00100000, 4, 0x0547); put(c, w, 8, class << 16 | 1, 4, 0); put(c, w, 0x10, 0, 4, ~(BAR_SIZE - 1));
    put(c, w, 0x2c, type << 16 | 0x1af4, 4, 0); put(c, w, 0x34, 0x40, 1, 0); put(c, w, 0x3c, 0, 1, 0xff);
    static const u16 at[4] = {0, 0x3000, 0x1000, 0x2000};                    /* common, notify, ISR, device */
    for (u32 t = 1; t <= 4; t++) {
        u32 o = 0x40 + 0x14 * (t - 1);
        put(c, w, o, 0x09 | (t < 4 ? o + 0x14 : 0x98) << 8 | (t == 2 ? 20 : 16) << 16 | t << 24, 4, 0); put(c, w, o + 8, at[t - 1], 4, 0); put(c, w, o + 12, t == 1 ? 0x38 : 0x100, 4, 0);
    }
    put(c, w, 0x98, 0x11 | (nvec - 1) << 16, 4, 0xc0000000); put(c, w, 0x9c, 0x4000, 4, 0); put(c, w, 0xa0, 0x5000, 4, 0);     /* MSI-X */
    for (u32 v = 0; v < nvec; v++) d->msix[v][3] = 1;
    d->nq = nq; d->nvec = nvec; d->feat = feat; d->on = 1; for (u32 i = 0; i < nq; i++) d->q[i].size = QMAX;
}
void vdisk_init(void) {
    put(host[0], host[1], 0, 0x1a05106b, 4, 0); put(host[0], host[1], 8, 0x06000000, 4, 0); put(host[0], host[1], 4, 0, 2, 0x0547);
    make(VD_KEYBOARD, 18, 0x0980, 2, 3, 1ULL << 32); make(VD_MOUSE, 18, 0x0980, 2, 3, 1ULL << 32);   /* virtio input, version 1 only */
    sectors = usb_disk(); if (!sectors) return;
    make(VD_DISK, 2, 0x0100, 1, 2, 1ULL << 32 | 1 << 28 | 1 << 9 | 1 << 6 | 1 << 2 | 1 << 1);       /* version 1, indirect, flush, block size, limits */
    LOG("[mon] disk"); logkv("sectors", sectors); LOG("\n");
}
static u32 rd_cfg(const u8 *c, u32 o, u32 n) { u32 v = 0; for (u32 i = 0; i < n; i++) v |= (u32)c[o + i] << 8 * i; return v; }

int vq_ram(u64 a, u64 n) { return a >= GUEST_PA && n <= GUEST_SIZE && a - GUEST_PA <= GUEST_SIZE - n; }
Vq *vq_get(u32 k, u32 q) { Vdev *d = &vd[k]; return d->on && q < d->nq && d->q[q].on && vq_ram(d->q[q].desc, 16 * d->q[q].size) && vq_ram(d->q[q].avail, 6 + 2 * d->q[q].size) && vq_ram(d->q[q].used, 6 + 8 * d->q[q].size) ? &d->q[q] : 0; }
static void send(Vdev *d, u32 vec) {
    if (vec >= d->nvec || !(d->cfg[0x9b] & 0x80)) return;
    if (d->cfg[0x9b] & 0x40 || d->msix[vec][3] & 1) { d->pend |= 1u << vec; return; }                 /* masked: sent once unmasked */
    d->pend &= ~(1u << vec); gic_msi(d->msix[vec][2]);
}
static void interrupt(Vdev *d, Vq *q) { d->isr |= 1; if (!(*(volatile u16 *)q->avail & 1)) send(d, q->vec); }
void vq_interrupt(u32 k, Vq *q) { interrupt(&vd[k], q); }
/* The next buffer the driver offers: its first descriptor. Returns its head, ~0u when there is none. */
u32 vq_next(Vq *q, u64 *addr, u32 *len, u32 *flags) {
    volatile u16 *av = (u16 *)q->avail; __asm__ volatile("dmb ish");
    if (q->last == av[1]) return ~0u;
    u32 head = av[2 + q->last % q->size]; q->last++; *addr = 0; *len = 0; *flags = 0;
    if (head < q->size) { Desc d = ((Desc *)q->desc)[head]; if (vq_ram(d.addr, d.len)) { *addr = d.addr; *len = d.len; *flags = d.flags; } }
    return head;
}
u32 vq_waiting(Vq *q) { __asm__ volatile("dmb ish"); return (u16)(((volatile u16 *)q->avail)[1] - q->last); }
void vq_used(Vq *q, u32 head, u32 len) {
    volatile u16 *us = (u16 *)q->used; volatile u32 *e = (u32 *)(q->used + 4) + 2 * (us[1] % q->size); e[0] = head; e[1] = len;
    __asm__ volatile("dmb ish"); us[1]++;
}

/* The data pieces of one request are consecutive sectors: up to 64 KiB of them go to the stick as one command. */
#define SG 16
static struct { u64 a; u32 len; } sg[SG]; static u32 nsg, sgbytes, sgwr; static u64 sgsec, merged;
static int sg_flush(void) {
    if (!nsg) return 1;
    u32 n = nsg; nsg = 0; u8 *b = usb_buf(); int ok = 0;
    if (b && n > 1) {
        u32 at = 0;
        if (sgwr) for (u32 i = 0; i < n; i++) { copy64((u64)b + at, sg[i].a, sg[i].len); at += sg[i].len; }
        ok = usb_rw_buf(sgwr, sgsec, sgbytes / 512);
        if (ok && !sgwr) { at = 0; for (u32 i = 0; i < n; i++) { copy64(sg[i].a, (u64)b + at, sg[i].len); at += sg[i].len; } }
        if (ok) merged += n - 1;
    }
    if (!ok) { u64 sec = sgsec; ok = 1; for (u32 i = 0; i < n && ok; i++) { ok = usb_rw(sgwr, sec, sg[i].a, sg[i].len / 512); sec += sg[i].len / 512; } }
    return ok;
}
static int sg_add(int wr, u64 sector, u64 a, u32 len) {                    /* 0: failed (an earlier piece, or this one) */
    int ok = 1;
    if (nsg && (nsg == SG || (u32)wr != sgwr || sector != sgsec + sgbytes / 512 || sgbytes + len > 0x10000)) ok = sg_flush();
    if (len > 0x10000 || (len & 63) || (a & 63)) { int r = sg_flush() && ok; return usb_rw(wr, sector, a, len / 512) && r; }
    if (!nsg) { sgsec = sector; sgbytes = 0; sgwr = wr; }
    sg[nsg].a = a; sg[nsg].len = len; nsg++; sgbytes += len;
    return ok;
}
static u32 request(Vq *q, u32 head) {                                       /* a disk request; returns bytes written to memory */
    u64 table = q->desc, sector = 0; u32 i = head, n = 0, type = ~0u, size = q->size, out = 0; u8 status = 0;
    nsg = 0;
    for (u32 left = 1024; left; left--) {
        if (i >= size || !vq_ram(table + 16 * i, 16)) return out;
        Desc d = ((Desc *)table)[i];
        if (d.flags & 4) { if (table != q->desc || !vq_ram(d.addr, d.len)) return out; table = d.addr; size = d.len / 16; i = 0; continue; }
        if (!vq_ram(d.addr, d.len)) return out;
        int last = !(d.flags & 1);
        if (n++ == 0) { if (d.len < 16) return out; type = *(u32 *)d.addr; sector = *(u64 *)(d.addr + 8); }
        else if (last) { if (!sg_flush() && !status) status = 1; if (!(d.flags & 2) || !d.len) return out; *(u8 *)(d.addr + d.len - 1) = status; return out + 1; }
        else if (type <= 1) {
            u32 s = d.len / 512; int wr = type == 1;
            if (status || d.len & 511 || wr == !!(d.flags & 2) || sector > sectors || s > sectors - sector || !sg_add(wr, sector, d.addr, d.len)) { status = 1; if (failed++ < 20) { LOG("[mon] disk error"); logkv("write", wr); logkv("sector", sector); logkv("n", s); LOG("\n"); } }
            else if (wr) writes += s; else { reads += s; out += d.len; }
            sector += s;
        } else if (type == 8 && d.flags & 2) { static const char id[20] = "malum-pi4"; for (u32 k = 0; k < d.len && k < 20; k++) ((u8 *)d.addr)[k] = id[k]; out += d.len; }
        else status = 2;
        if (type == 4 && !usb_flush()) status = 1;
        i = d.next;
    }
    return out;
}
static void disk_notify(void) {
    Vq *q = vq_get(VD_DISK, 0); if (!q) return;
    volatile u16 *av = (u16 *)q->avail; int any = 0;
    for (;;) {
        __asm__ volatile("dmb ish"); if (q->last == av[1]) break;
        u32 head = av[2 + q->last % q->size], len = request(q, head); q->last++;
        vq_used(q, head, len); any = 1;
    }
    if (any) interrupt(&vd[VD_DISK], q);
}
static void reset(u32 k) {
    Vdev *d = &vd[k]; d->dfsel = d->gfsel = d->status = d->qsel = d->isr = d->pend = 0; d->gf = 0; d->msixcfg = 0xffff;
    for (u32 i = 0; i < d->nq; i++) { Vq *q = &d->q[i]; q->on = q->last = 0; q->size = QMAX; q->vec = 0xffff; q->desc = q->avail = q->used = 0; }
    if (k != VD_DISK) vinput_reset(k);
}
static void half(u64 *r, u32 o, u32 n, u64 v) { if (n == 8) *r = v; else { u32 s = (o & 4) * 8; *r = (*r & ~(0xffffffffULL << s)) | (v & 0xffffffff) << s; } }

static u64 bar(u32 k, u32 o, int wr, u32 n, u64 v) {
    Vdev *d = &vd[k];
    if (o < 0x1000) {
        Vq *q = d->qsel < d->nq ? &d->q[d->qsel] : 0;
        if (wr) switch (o) {
            case 0x00: d->dfsel = v; break;
            case 0x08: d->gfsel = v; break;
            case 0x0c: if (d->gfsel < 2) half(&d->gf, d->gfsel * 4, 4, v); break;
            case 0x10: d->msixcfg = v; break;
            case 0x14: if (!v) reset(k); else { if (v & 8 && d->gf & ~d->feat) v &= ~8u; d->status = v; } break;
            case 0x16: d->qsel = v; break;
            case 0x18: if (q && v && v <= QMAX && !(v & (v - 1))) q->size = v; break;
            case 0x1a: if (q) q->vec = v; break;
            case 0x1c: if (q) { q->on = v & 1; q->last = 0; } break;
            case 0x20: case 0x24: if (q) half(&q->desc, o, n, v); break;
            case 0x28: case 0x2c: if (q) half(&q->avail, o, n, v); break;
            case 0x30: case 0x34: if (q) half(&q->used, o, n, v); break;
        } else switch (o) {
            case 0x00: return d->dfsel; case 0x04: return d->dfsel < 2 ? (u32)(d->feat >> 32 * d->dfsel) : 0;
            case 0x08: return d->gfsel; case 0x0c: return d->gfsel < 2 ? (u32)(d->gf >> 32 * d->gfsel) : 0;
            case 0x10: return n == 4 ? d->msixcfg | d->nq << 16 : d->msixcfg; case 0x12: return d->nq; case 0x14: return n == 4 ? d->status | d->qsel << 16 : d->status; case 0x15: return 0; case 0x16: return d->qsel;
            case 0x18: return q ? q->size : 0; case 0x1a: return q ? q->vec : 0xffff; case 0x1c: return q ? q->on : 0; case 0x1e: return 0;
            case 0x20: return q ? q->desc : 0; case 0x24: return q ? q->desc >> 32 : 0; case 0x28: return q ? q->avail : 0; case 0x2c: return q ? q->avail >> 32 : 0;
            case 0x30: return q ? q->used : 0; case 0x34: return q ? q->used >> 32 : 0;
        }
        return 0;
    }
    if (o < 0x2000) { u32 r = d->isr; if (!wr) d->isr = 0; return r; }
    if (o < 0x3000) {
        if (k != VD_DISK) return vinput_config(k, o - 0x2000, wr, n, v);
        static u8 c[64]; *(u64 *)c = sectors; *(u32 *)(c + 8) = 0x100000; *(u32 *)(c + 12) = 126; *(u32 *)(c + 20) = 512;
        u64 r = 0; for (u32 i = 0; i < n && o - 0x2000 + i < 64; i++) r |= (u64)c[o - 0x2000 + i] << 8 * i;
        return r;
    }
    if (o < 0x4000) { if (wr) { if (k == VD_DISK) disk_notify(); else vinput_notify(k, v & 0xffff); } return 0; }
    if (o < 0x4000 + 16 * d->nvec) {
        u32 vec = (o - 0x4000) / 16, *e = &d->msix[vec][(o & 15) / 4];
        if (!wr) return n == 8 && (o & 7) == 0 ? e[0] | (u64)e[1] << 32 : e[0];
        e[0] = v; if (n == 8 && (o & 7) == 0) e[1] = v >> 32;
        if (d->pend >> vec & 1 && !(d->msix[vec][3] & 1)) send(d, vec);
        return 0;
    }
    if (o == 0x5000 && !wr) return d->pend;
    return 0;
}
int vdisk_mmio(u64 ipa, int wr, u32 n, u64 *v) {
    if (ipa - ECAM_PA < 0x10000000) {
        u32 a = ipa - ECAM_PA, f = a >> 12, o = a & 0xfff;                   /* bus, device, function */
        u8 *c = 0, *m = 0; Vdev *d = 0;
        if (f == 0) { c = host[0]; m = host[1]; }
        else if (f % 8 == 0 && f / 8 <= NVDEV && vd[f / 8 - 1].on) { d = &vd[f / 8 - 1]; c = d->cfg; m = d->wmask; }
        if (!c) { if (!wr) *v = ~0ULL >> (64 - 8 * n); return 1; }
        if (o + n > 256) { if (!wr) *v = 0; return 1; }
        if (!wr) { *v = rd_cfg(c, o, n); return 1; }
        u32 was = d ? c[0x9b] : 0;
        for (u32 i = 0; i < n; i++) c[o + i] = (c[o + i] & ~m[o + i]) | (*v >> 8 * i & m[o + i]);
        if (d && d->pend && (was & 0x40) && !(c[0x9b] & 0x40)) for (u32 vec = 0; vec < d->nvec; vec++) if (d->pend >> vec & 1) send(d, vec);
        return 1;
    }
    for (u32 k = 0; k < NVDEV; k++) {
        Vdev *d = &vd[k]; u32 b = rd_cfg(d->cfg, 0x10, 4);
        if (d->on && b && d->cfg[4] & 2 && ipa - b < BAR_SIZE) { u64 r = bar(k, ipa - b, wr, n, *v); if (!wr) *v = r; return 1; }
    }
    return 0;
}
/* Every second. macOS drops a message that arrives while it has the interrupt paused, and then waits for it forever.
 * Nothing tells us it was dropped, so repeat it while no new request comes; one too many only makes the driver look. */
void vdisk_tick(void) {
    static u16 seen; static u32 again; Vq *q = vq_get(VD_DISK, 0);
    if (!q || seen != q->last) { seen = q ? q->last : 0; again = 0; }
    else if (q->last && again < 3) { again++; if (!(*(volatile u16 *)q->avail & 1)) send(&vd[VD_DISK], q->vec); }
    vinput_tick();
}
void vdisk_status(void) { if (vd[VD_DISK].on) { logkv("disk read", reads); logkv("written", writes); logkv("errors", failed); logkv("merged", merged); } }
/* What a stuck disk looks like: seen, answered and used positions, and where its interrupt is. */
void vdisk_debug(void) {
    Vdev *d = &vd[VD_DISK]; Vq *q = &d->q[0]; if (!d->on) return;
    LOG("\n[mon] disk"); vdisk_status(); logkv("on", q->on); logkv("status", d->status); logkv("features", d->gf); logkv("last", q->last); logkv("vec", q->vec); logkv("cmd", d->cfg[4]); logkv("bar", rd_cfg(d->cfg, 0x10, 4)); logkv("msix", d->cfg[0x9b]); logkv("masked", d->msix[0][3] | d->msix[1][3] << 4); logkv("irq", d->msix[0][2]); logkv("isr", d->isr);
    if (q->on && vq_ram(q->avail, 6) && vq_ram(q->used, 6)) { logkv("avail", ((u16 *)q->avail)[1]); logkv("noirq", ((u16 *)q->avail)[0]); logkv("used", ((u16 *)q->used)[1]); }
    vinput_debug(); gic_debug(); LOG("\n");
}
