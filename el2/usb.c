/* The USB stick the Pi booted from, and its keyboards and mice: PCIe bridge, xHCI, hubs, bulk-only storage, FAT32, HID.
 * macOS has no driver for any of this. The stick holds LOG.TXT and macOS's disk (vdisk.c); its transfers are polled,
 * one at a time. The only sectors of the first partition ever written are those of a LOG.TXT that already exists and
 * starts with our marker. Keyboards and mice speak the boot protocol; their reports are collected about every 10 ms
 * (usb_poll) and handed to macOS's virtio keyboard and mouse (vinput.c). */
#include "mon.h"
#define DMA_SIZE 0x200000u
#define RING 128
typedef struct { u32 a, b, c, d; } Trb;
typedef struct { Trb *t; u32 i, cycle; } Ring;
typedef struct { u32 slot, speed, route, port, depth, mps0, tt; u32 *in, *out; Ring ep0, bin, bout; u32 ein, eout; } Dev;
static u64 x, op, rt, db; static u32 brk_, ctxsz, nports, ndev; static u64 *dcbaa; static Ring cmd; static Trb *ev; static u32 evi, evc;
static Dev devs[12]; static u8 *buf, *big; static u32 tag; static const char *step; static u32 lastcode;
static u32 p2, p2n, part, spc, fatlba, datalba, logclus, logsize; static Dev *disk;
typedef struct { Dev *d; u32 ep, kind, iface, len, ival, bad, fails, said; Ring r; u8 *data, prev[8]; } Hid;    /* kind: 1 keyboard, 2 mouse */
static Hid hids[6]; static u32 nhid; static u64 reports;
static int hid_done(const Trb *v);

static u64 ms(void) { return RD(cntpct_el0) / (timer_hz / 1000); }
static void wait_ms(u32 n) { u64 t = ms(); while (ms() - t <= n) __asm__ volatile("yield"); }
#define UNTIL(cond, n) ({ u64 _t = ms(); int _ok; while (!(_ok = !!(cond)) && ms() - _t <= (n)); _ok || (cond); })
#define SY() __asm__ volatile("dsb sy" ::: "memory")
static u32 r32(u64 a) { u32 v = MMIO(a); SY(); return v; }
static void w32(u64 a, u32 v) { SY(); MMIO(a) = v; SY(); }
static void w64(u64 a, u64 v) { w32(a, (u32)v); w32(a + 4, v >> 32); }
static int say(const char *what) { step = what; return 0; }
static void copy(void *d, const void *s, u32 n) { u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; }
/* Uncached memory shared with the controller. */
static void *mem(u32 size, u32 align) {
    brk_ = (brk_ + align - 1) & ~(align - 1); u64 a = USB_PA + brk_; brk_ += size;
    if (brk_ > DMA_SIZE) return 0;
    for (u32 i = 0; i < size; i += 4) *(volatile u32 *)(a + i) = 0;
    return (void *)a;
}
static u32 le16(const u8 *p) { return p[0] | p[1] << 8; }
static u32 le32(const u8 *p) { return le16(p) | le16(p + 2) << 16; }

/* ---- xHCI ---- */
static int ring_new(Ring *r) {
    r->t = mem(RING * 16, 4096); r->i = 0; r->cycle = 1; if (!r->t) return 0;
    u64 a = (u64)r->t; r->t[RING - 1] = (Trb){(u32)a, a >> 32, 0, 6 << 10 | 2}; return 1;           /* link, toggle cycle */
}
static u64 push(Ring *r, u32 a, u32 b, u32 c, u32 d) {
    volatile Trb *t = &r->t[r->i]; t->a = a; t->b = b; t->c = c; SY(); t->d = (d & ~1u) | r->cycle; SY();
    if (++r->i == RING - 1) { r->t[r->i].d = 6 << 10 | 2 | (d & 1 << 4) | r->cycle; SY(); r->i = 0; r->cycle ^= 1; }
    return (u64)t;
}
static int next_event(Trb *v) {
    volatile Trb *e = &ev[evi]; SY();
    if ((e->d & 1) != evc) return 0;
    SY(); *v = (Trb){e->a, e->b, e->c, e->d};
    if (++evi == RING) { evi = 0; evc ^= 1; }
    w64(rt + 0x38, (u64)&ev[evi] | 8); return 1;
}
/* Wait for a command completion (slot = 0) or a transfer event of an endpoint. Returns the completion code, 0 on timeout.
 * Keyboard and mouse reports that come meanwhile go on to macOS. */
static u32 event(u32 slot, u32 ep, u32 limit, Trb *out) {
    u64 t0 = ms(); Trb v;
    while (ms() - t0 <= limit) {
        if (!next_event(&v)) continue;
        u32 type = v.d >> 10 & 63;
        if (slot ? type == 32 && v.d >> 24 == slot && (v.d >> 16 & 31) == ep : type == 33) { if (out) *out = v; return lastcode = v.c >> 24; }
        if (type == 32) hid_done(&v);
    }
    return lastcode = 0;
}
static u32 command(u64 ptr, u32 d, u32 *slot) {
    Trb e; push(&cmd, (u32)ptr, ptr >> 32, 0, d); w32(db, 0); u32 c = event(0, 0, 3000, &e);
    if (c && slot) *slot = e.d >> 24;
    return c;
}
static u32 *ctx(u32 *base, u32 n) { return base + n * ctxsz / 4; }
static int recover(Dev *d, u32 ep, Ring *r) {                                /* after a stall: restart the endpoint's ring */
    if (command(0, 14 << 10 | ep << 16 | d->slot << 24, 0) != 1) return 0;
    return command((u64)&r->t[r->i] | r->cycle, 16 << 10 | ep << 16 | d->slot << 24, 0) == 1;
}
/* Control transfer through the shared buffer. Returns bytes moved, or -1. */
static int control(Dev *d, u32 type, u32 req, u32 val, u32 idx, u32 len) {
    int in = type >> 7; Trb e;
    push(&d->ep0, type | req << 8 | val << 16, idx | len << 16, 8, 2 << 10 | 1 << 6 | (len ? in ? 3 : 2 : 0) << 16);
    if (len) push(&d->ep0, (u32)(u64)buf, (u64)buf >> 32, len, 3 << 10 | in << 16 | 1 << 2 | 1 << 5);
    push(&d->ep0, 0, 0, 0, 4 << 10 | (len && in ? 0 : 1) << 16 | 1 << 5);
    w32(db + 4 * d->slot, 1); int got = 0;
    for (int n = len ? 2 : 1; n; n--) {
        u32 c = event(d->slot, 1, 2000, &e);
        if (c != 1 && c != 13) { if (c) recover(d, 1, &d->ep0); return -1; }
        if (n == 2) got = len - (e.c & 0xffffff);
    }
    return got;
}
static int bulk(Dev *d, int in, u8 *p, u32 len) {
    u32 ep = in ? d->ein : d->eout; Ring *r = in ? &d->bin : &d->bout; Trb e;
    push(r, (u32)(u64)p, (u64)p >> 32, len, 1 << 10 | 1 << 5 | 1 << 2);
    w32(db + 4 * d->slot, ep); u32 c = event(d->slot, ep, 20000, &e);
    if (c == 1 || c == 13) return len - (e.c & 0xffffff);
    if (c == 6 && recover(d, ep, r)) { control(d, 2, 1, 0, ep / 2 | in << 7, 0); return -2; }          /* clear halt */
    return -1;
}

/* ---- bulk-only storage ---- */
static int scsi(Dev *d, const u8 *cdb, u32 clen, int in, u8 *data, u32 len) {
    u8 *w = buf + 0xf000; for (u32 i = 0; i < 31; i++) w[i] = 0;
    w[0] = 'U'; w[1] = 'S'; w[2] = 'B'; w[3] = 'C'; tag++; for (int i = 0; i < 4; i++) { w[4 + i] = tag >> 8 * i; w[8 + i] = len >> 8 * i; }
    w[12] = in ? 0x80 : 0; w[14] = clen; for (u32 i = 0; i < clen; i++) w[15 + i] = cdb[i];
    if (bulk(d, 0, w, 31) != 31) return -1;
    int got = len ? bulk(d, in, data, len) : 0; if (got == -1) return -1;
    int s = bulk(d, 1, w, 13); if (s == -2) s = bulk(d, 1, w, 13);
    if (s != 13 || le32(w) != 0x53425355 || le32(w + 4) != tag) return -1;
    return w[12] ? -2 : got;
}
static int rw(Dev *d, int write, u32 lba, u8 *data, u32 n) {
    u8 c[10] = {write ? 0x2a : 0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, n >> 8, n, 0};
    for (int t = 0; t < 3; t++) {
        if (scsi(d, c, 10, !write, data, n * 512) == (int)(n * 512)) return 1;
        u8 s[6] = {3, 0, 0, 0, 18, 0}; scsi(d, s, 6, 1, buf + 0xe000, 18);
    }
    return 0;
}
static int ready(Dev *d) {
    for (int t = 0; t < 25; t++) {
        static const u8 tur[6], sense[6] = {3, 0, 0, 0, 18, 0}, cap[10] = {0x25};
        int r = scsi(d, tur, 6, 1, 0, 0);
        if (r == 0) return scsi(d, cap, 10, 1, buf, 8) == 8 ? buf[4] == 0 && buf[5] == 0 && buf[6] == 2 && buf[7] == 0 : 0;
        if (r == -1) return 0;
        scsi(d, sense, 6, 1, buf, 18); wait_ms(100);
    }
    return 0;
}
/* Find LOG.TXT on the first partition. */
static int find_log(Dev *d) {
    say("reading the partition"); if (!rw(d, 0, 0, buf, 1) || le16(buf + 510) != 0xaa55) return 0;
    if (buf[450] != 0x0c && buf[450] != 0x0b) return say("no FAT32 partition");
    p2 = 0; if (buf[466] == 0xaf) { p2 = le32(buf + 470); p2n = le32(buf + 474); }
    part = le32(buf + 454); if (!rw(d, 0, part, buf, 1)) return 0;
    if (le16(buf + 510) != 0xaa55 || le16(buf + 11) != 512 || !buf[13] || le16(buf + 22)) return say("no FAT32 file system");
    spc = buf[13]; fatlba = part + le16(buf + 14); datalba = fatlba + buf[16] * le32(buf + 36);
    u32 c = le32(buf + 44); say("LOG.TXT not found");
    for (u32 n = 0; n < 256 && c >= 2 && c < 0x0ffffff8; n++) {
        for (u32 s = 0; s < spc; s++) {
            if (!rw(d, 0, datalba + (c - 2) * spc + s, buf, 1)) return say("reading the directory");
            for (u8 *e = buf; e < buf + 512; e += 32) {
                static const u8 name[] = "LOG     TXT"; u32 k = 0;
                if (!e[0]) return 0;
                while (k < 11 && e[k] == name[k]) k++;
                if (k < 11 || e[11] & 0x18) continue;
                logclus = le16(e + 26) | le16(e + 20) << 16; logsize = le32(e + 28);
                if (logclus < 2 || !rw(d, 0, datalba + (logclus - 2) * spc, buf, 1)) return say("reading LOG.TXT");
                static const u8 mark[] = "malum-pi4 log";
                for (k = 0; k < 13; k++) if (buf[k] != mark[k]) return say("LOG.TXT is not ours");
                /* The Pi has no clock that keeps time while it is off. usb_write puts the time of the last save after
                 * the mark; starting from it, time never goes back from one boot to the next. */
                u64 t = 0; for (k = 14; k < 24 && buf[13] == ' ' && buf[k] >= '0' && buf[k] <= '9'; k++) t = t * 10 + buf[k] - '0';
                if (k == 24 && t > build_epoch) { build_epoch = t; LOG("[usb] clock starts from the last save in LOG.TXT"); logkv("time", t); LOG("\n"); }
                return 1;
            }
        }
        if (!rw(d, 0, fatlba + c / 128, buf, 1)) return say("reading the FAT");
        c = le32(buf + c % 128 * 4) & 0x0fffffff;
    }
    return 0;
}

/* ---- enumeration ---- */
static int storage(Dev *d, u32 total) {                                      /* buf: configuration descriptor */
    u8 conf = buf[5], *p = buf, *e = buf + total; int on = 0; u32 in = 0, out = 0, mi = 0, mo = 0;
    for (; p + 2 <= e && p[0] >= 2 && p + p[0] <= e; p += p[0]) {
        if (p[1] == 4) on = p[3] == 0 && p[5] == 8 && p[6] == 6 && p[7] == 0x50;
        if (p[1] == 5 && on && (p[3] & 3) == 2) { if (p[2] & 0x80) { in = p[2] & 15; mi = le16(p + 4) & 0x7ff; } else { out = p[2] & 15; mo = le16(p + 4) & 0x7ff; } }
        if (in && out) break;
    }
    if (!in || !out) return 0;
    d->ein = in * 2 + 1; d->eout = out * 2; if (!ring_new(&d->bin) || !ring_new(&d->bout)) return say("out of memory");
    u32 last = d->ein > d->eout ? d->ein : d->eout, *ic = d->in;
    for (u32 i = 0; i < 33 * ctxsz / 4; i++) ic[i] = 0;
    ic[1] = 1 | 1u << d->ein | 1u << d->eout; copy(ctx(ic, 1), d->out, 32); ctx(ic, 1)[0] = (ctx(ic, 1)[0] & 0x07ffffff) | last << 27; ctx(ic, 1)[3] = 0;
    for (int k = 0; k < 2; k++) {
        u32 *c = ctx(ic, 1 + (k ? d->ein : d->eout)); u64 r = (u64)(k ? d->bin.t : d->bout.t);
        c[1] = 3 << 1 | (k ? 6 : 2) << 3 | (k ? mi : mo) << 16; c[2] = (u32)r | 1; c[3] = r >> 32; c[4] = 4096;
    }
    say("configuring the stick");
    if (command((u64)ic, 12 << 10 | d->slot << 24, 0) != 1 || control(d, 0, 9, conf, 0, 0) < 0) return 0;
    say("stick not ready"); if (!ready(d)) return 0;
    logclus = 0; return find_log(d) || p2;
}
/* ---- keyboards and mice ---- */
static void hid_queue(Hid *h) { push(&h->r, (u32)(u64)h->data, (u64)h->data >> 32, h->len, 1 << 10 | 1 << 5 | 1 << 2); w32(db + 4 * h->d->slot, h->ep); }
/* A report came, or the endpoint failed. Only queues the next transfer: no waiting here, this runs inside event(). */
static int hid_done(const Trb *v) {
    for (u32 i = 0; i < nhid; i++) {
        Hid *h = &hids[i]; u32 c = v->c >> 24;
        if (h->d->slot != v->d >> 24 || h->ep != (v->d >> 16 & 31)) continue;
        if (c != 1 && c != 13) { h->bad = c; if (h->said < 3) { h->said++; LOG("[usb] report failed"); logkv("endpoint", h->ep); logkv("code", c); LOG("\n"); } return 1; }
        u32 n = h->len - (v->c & 0xffffff); if (n > h->len) n = 0;
        reports++; h->fails = 0;
        if (h->said < 3) { h->said++; LOG("[usb] report"); logkv("endpoint", h->ep); logkv("bytes", n); logkv("data", n >= 8 ? *(u64 *)h->data : n >= 4 ? *(u32 *)h->data : h->data[0]); LOG("\n"); }   /* the first few: what this device sends */
        if (h->kind == 1) vinput_keyboard(h->prev, h->data, n); else vinput_mouse(h->data, n);
        hid_queue(h); return 1;
    }
    return 0;
}
/* Boot-protocol keyboards and mice among the device's interfaces: set them up and start listening. buf: configuration descriptor */
static int hid(Dev *d, u32 total) {
    u8 conf = buf[5], *p = buf, *e = buf + total; u32 kind = 0, iface = 0, n = 0, last = 1;
    for (; p + 2 <= e && p[0] >= 2 && p + p[0] <= e; p += p[0]) {
        if (p[1] == 4) { iface = p[2]; kind = p[3] == 0 && p[5] == 3 && p[6] == 1 && (p[7] == 1 || p[7] == 2) ? p[7] : 0; }
        if (p[1] == 5 && p[0] >= 7 && kind && (p[3] & 3) == 3 && p[2] & 0x80 && nhid + n < sizeof hids / sizeof *hids) {
            hids[nhid + n++] = (Hid){.d = d, .ep = (p[2] & 15) * 2 + 1, .kind = kind, .iface = iface, .len = le16(p + 4) & 0x7ff, .ival = p[6]}; kind = 0;
        }
    }
    if (!n) { LOG("[usb]   no keyboard or mouse that speaks the boot protocol\n"); return 0; }
    u32 *ic = d->in; for (u32 i = 0; i < 33 * ctxsz / 4; i++) ic[i] = 0;
    ic[1] = 1;
    for (u32 i = 0; i < n; i++) {
        Hid *h = &hids[nhid + i]; if (!h->len) h->len = 8;
        if (!ring_new(&h->r) || !(h->data = mem(h->len, 64))) return 0;
        u32 iv = 3, *c = ctx(ic, 1 + h->ep); u64 r = (u64)h->r.t;            /* the period, as 2^iv x 125 us */
        if (d->speed >= 3) iv = h->ival ? (h->ival > 16 ? 16 : h->ival) - 1 : 0; else { for (u32 b = h->ival; b > 1; b >>= 1) iv++; if (iv > 10) iv = 10; }
        c[0] = iv << 16; c[1] = 3 << 1 | 7 << 3 | h->len << 16; c[2] = (u32)r | 1; c[3] = r >> 32; c[4] = h->len << 16 | h->len;
        ic[1] |= 1u << h->ep; if (h->ep > last) last = h->ep;
    }
    copy(ctx(ic, 1), d->out, 32); ctx(ic, 1)[0] = (ctx(ic, 1)[0] & 0x07ffffff) | last << 27; ctx(ic, 1)[3] = 0;
    if (command((u64)ic, 12 << 10 | d->slot << 24, 0) != 1 || control(d, 0, 9, conf, 0, 0) < 0) { LOG("[usb]   keyboard or mouse: setup failed\n"); return 0; }
    for (u32 i = 0; i < n; i++) {
        Hid *h = &hids[nhid + i];
        control(h->d, 0x21, 11, 0, h->iface, 0); control(h->d, 0x21, 10, 0, h->iface, 0);    /* boot protocol; report only changes */
        LOG(h->kind == 1 ? "[usb]   keyboard" : "[usb]   mouse"); logkv("endpoint", h->ep); logkv("interval", h->ival); LOG("\n");
        hid_queue(h);
    }
    nhid += n; return 1;
}
/* About every 10 ms, from the heartbeat: the reports that came, and endpoints to restart after an error (unplugged,
 * or a transfer gone bad). */
void usb_poll(void) {
    Trb v; if (!nhid) return;
    { void vinput_poll_start(void); vinput_poll_start(); }
    while (next_event(&v)) if ((v.d >> 10 & 63) == 32) hid_done(&v);
    for (u32 i = 0; i < nhid; i++) {
        Hid *h = &hids[i]; if (!h->bad) continue;
        if (h->fails >= 20) continue;                                        /* gone: leave it */
        u32 c = h->bad; h->bad = 0; h->fails++;
        recover(h->d, h->ep, &h->r);                                         /* fails if it was not halted: the ring goes on as it is */
        if (c == 6) control(h->d, 2, 1, 0, h->ep / 2 | 0x80, 0);                 /* stalled: clear the halt */
        hid_queue(h);
    }
}
/* The keyboards' lights (num, caps and scroll lock), as macOS's keyboard sets them. */
void usb_leds(u8 leds) {
    for (u32 i = 0; i < nhid; i++) {
        Hid *h = &hids[i]; if (h->kind != 1 || h->fails >= 20) continue;
        buf[0] = leds; control(h->d, 0x21, 9, 0x200, h->iface, 1);          /* SET_REPORT, output */
    }
}
void usb_hid_debug(void) { logkv("usb-hid", nhid); logkv("reports", reports); for (u32 i = 0; i < nhid; i++) { logkv(hids[i].kind == 1 ? "kbd-fails" : "mouse-fails", hids[i].fails); } }

/* ---- enumeration ---- */
static int attach(u32 port, u32 route, u32 depth, u32 speed, u32 tt);
static int hub(Dev *d) {
    if (d->speed == 4 || d->depth >= 3) return 0;                            /* an external USB 3 hub also shows up as USB 2 */
    if (control(d, 0, 9, buf[5], 0, 0) < 0 || control(d, 0xa0, 6, 0x2900, 0, 9) < 7) return say("hub");
    u32 n = buf[2], delay = buf[5] * 2, think = buf[3] >> 5 & 3; int ok = 0; if (n > 15) n = 15;
    u32 *ic = d->in; for (u32 i = 0; i < 33 * ctxsz / 4; i++) ic[i] = 0;
    ic[1] = 1; copy(ctx(ic, 1), d->out, 32); ctx(ic, 1)[0] |= 1 << 26; ctx(ic, 1)[1] = (ctx(ic, 1)[1] & 0xffffff) | n << 24; ctx(ic, 1)[3] = 0;
    if (d->speed == 3) ctx(ic, 1)[2] = (ctx(ic, 1)[2] & ~(3u << 16)) | think << 16;           /* a USB 2 hub's transaction translator */
    command((u64)ic, 12 << 10 | d->slot << 24, 0);
    for (u32 p = 1; p <= n; p++) control(d, 0x23, 3, 8, p, 0);
    wait_ms(delay + 1000);
    for (u32 p = 1; p <= n; p++) {
        if (control(d, 0xa3, 0, 0, p, 4) < 4 || !(buf[0] & 1)) continue;
        control(d, 0x23, 1, 16, p, 0); if (control(d, 0x23, 3, 4, p, 0) < 0) continue;
        u32 st = 0; u64 t = ms(); do { wait_ms(10); if (control(d, 0xa3, 0, 0, p, 4) < 4) break; st = le32(buf); } while (!(st >> 20 & 1) && ms() - t < 800);
        control(d, 0x23, 1, 20, p, 0); wait_ms(20);
        LOG("[usb]   hub port"); logkv("n", p); logkv("status", st); LOG("\n");
        if (!(st & 2)) { LOG("[usb]   not enabled after reset\n"); continue; }
        u32 sp = st >> 9 & 1 ? 2 : st >> 10 & 1 ? 3 : 1;                    /* keyboards and mice are slower: they go through the translator */
        ok |= attach(d->port, d->route | p << 4 * d->depth, d->depth + 1, sp, d->speed == 3 && sp < 3 ? d->slot | p << 8 : d->tt);
    }
    return ok;
}
/* A device answers at this place: give it an address and look at what it is. Returns 1 once the log file is found.
 * tt: the slot and port of the USB 2 hub that translates for a slower device. */
static u32 nseen;                                                            /* devices that got as far as their "[usb] device" line */
static int attach_dev(u32 port, u32 route, u32 depth, u32 speed, u32 tt);
static int attach(u32 port, u32 route, u32 depth, u32 speed, u32 tt) {
    u32 seen = nseen; int r = attach_dev(port, route, depth, speed, tt);
    /* A device that fails before it says what it is left no trace (the keyboard that never showed up): say where it stopped. */
    if (nseen == seen) { LOG("[usb] failed"); logkv("port", port); logkv("route", route); logkv("speed", speed); LOG(": "); LOG(step); LOG("\n"); }
    return r;
}
static int attach_dev(u32 port, u32 route, u32 depth, u32 speed, u32 tt) {
    if (ndev >= sizeof devs / sizeof *devs) return 0;
    Dev *d = &devs[ndev++]; *d = (Dev){.speed = speed, .route = route, .port = port, .depth = depth, .mps0 = speed >= 4 ? 512 : speed == 3 ? 64 : 8, .tt = speed < 3 ? tt : 0};
    say("no slot"); if (command(0, 9 << 10, &d->slot) != 1 || !d->slot) return 0;
    d->in = mem(33 * ctxsz, 4096); d->out = mem(32 * ctxsz, 4096); if (!d->in || !d->out || !ring_new(&d->ep0)) return say("out of memory");
    dcbaa[d->slot] = (u64)d->out; u64 r = (u64)d->ep0.t;
    d->in[1] = 3; ctx(d->in, 1)[0] = route | speed << 20 | 1 << 27; ctx(d->in, 1)[1] = port << 16; ctx(d->in, 1)[2] = d->tt;
    u32 *c = ctx(d->in, 2); c[1] = 3 << 1 | 4 << 3 | d->mps0 << 16; c[2] = (u32)r | 1; c[3] = r >> 32; c[4] = 8;
    say("device does not take an address"); if (command((u64)d->in, 11 << 10 | d->slot << 24, 0) != 1) return 0;
    wait_ms(10); say("device does not answer");
    if (control(d, 0x80, 6, 0x100, 0, 8) < 8) { wait_ms(200); if (control(d, 0x80, 6, 0x100, 0, 8) < 8) return 0; }   /* slow ones: once more */
    if (speed < 3 && buf[7] != d->mps0) { d->mps0 = buf[7]; d->in[1] = 2; c[1] = (c[1] & 0xffff) | d->mps0 << 16; if (command((u64)d->in, 13 << 10 | d->slot << 24, 0) != 1) return 0; }
    if (control(d, 0x80, 6, 0x100, 0, 18) < 18) return 0;
    u32 cls = buf[4]; nseen++; LOG("[usb] device"); logkv("port", port); logkv("route", route); logkv("speed", speed); logkv("id", le16(buf + 8) << 16 | le16(buf + 10)); logkv("class", cls); LOG("\n");
    if (control(d, 0x80, 6, 0x200, 0, 9) < 9) return 0;
    u32 total = le16(buf + 2); if (total > 1024) total = 1024;
    if (control(d, 0x80, 6, 0x200, 0, total) < (int)total) return 0;
    if (cls == 9) return hub(d);
    if (disk) { hid(d, total); return 0; }
    say("no USB stick"); if (storage(d, total)) { disk = d; return 1; }
    const char *why = step; if (!hid(d, total)) { LOG("[usb]   "); LOG(why); LOG("\n"); }
    return 0;
}
static u32 psc(u32 p) { return r32(op + 0x400 + 16 * p); }
static void psc_set(u32 p, u32 bits) { w32(op + 0x400 + 16 * p, (psc(p) & ~0x80fe0012u) | bits); }    /* spare the write-1-to-act bits */
int usb_start(u64 base) {
    disk = 0; ndev = brk_ = nhid = 0; x = base; u32 cap = r32(x); say("no xHCI controller"); if (cap == ~0u || !(cap & 0xff)) return 0;
    op = x + (cap & 0xff); rt = x + (r32(x + 0x18) & ~31u); db = x + (r32(x + 0x14) & ~3u);
    u32 h1 = r32(x + 4), h2 = r32(x + 8); nports = h1 >> 24; ctxsz = r32(x + 0x10) & 4 ? 64 : 32;
    say("controller reset"); if (!UNTIL(!(r32(op + 4) & 1 << 11), 1000)) return 0;
    w32(op, r32(op) & ~1u); if (!UNTIL(r32(op + 4) & 1, 100)) return 0;
    w32(op, 2); wait_ms(2); if (!UNTIL(!(r32(op) & 2) && !(r32(op + 4) & 1 << 11), 1000)) return 0;
    u32 slots = h1 & 0xff, pads = (h2 >> 21 & 31) << 5 | h2 >> 27; if (slots > 32) slots = 32;
    dcbaa = mem(8 * 256, 4096); buf = mem(0x10000, 0x10000); big = mem(0x10000, 0x10000); u64 *pad = mem(8 * (pads + 1), 4096); if (!dcbaa || !buf || !big || !pad || pads > 64) return say("out of memory");
    for (u32 i = 0; i < pads; i++) pad[i] = (u64)mem(4096, 4096);
    dcbaa[0] = pads ? (u64)pad : 0;
    u64 *erst = mem(16, 64); ev = mem(RING * 16, 4096); evi = 0; evc = 1; if (!ev || !ring_new(&cmd)) return say("out of memory");
    erst[0] = (u64)ev; erst[1] = RING;
    w32(op + 0x38, slots); w64(op + 0x30, (u64)dcbaa); w64(op + 0x18, (u64)cmd.t | 1);
    w32(rt + 0x28, 1); w64(rt + 0x38, (u64)ev); w64(rt + 0x30, (u64)erst);
    w32(op, 1); say("controller does not run"); if (!UNTIL(!(r32(op + 4) & 1), 100)) return 0;
    for (u32 p = 0; p < nports; p++) if (!(psc(p) & 1 << 9)) psc_set(p, 1 << 9);
    wait_ms(700); say("nothing connected");
    u32 tried = 0; int found = 0;
    for (int late = 0; late < 2 && !found; late++) {                         /* some sticks take seconds to come back */
        for (u32 p = 0; p < nports; p++) {
            u32 s = psc(p); if (!(s & 1) || tried >> p & 1) continue;
            if (!(s & 2)) { psc_set(p, 1 << 4); if (!UNTIL(psc(p) & 1 << 21, 800)) continue; }
            psc_set(p, 0xfe0000); wait_ms(20); s = psc(p);
            tried |= 1u << p; if ((s & 3) == 3) found |= attach(p + 1, 0, 0, s >> 10 & 15, 0);     /* every port: keyboards and mice too */
        }
        if (!late && !found) wait_ms(2500);
    }
    return found;
}
/* Replace the contents of LOG.TXT; the rest of the file becomes empty lines. */
int usb_write(const u8 *log, u32 len) {
    u32 per = spc * 512, c = logclus, done = 0; u8 *out = buf + 0x8000;                              /* bounce buffer, at most 16 KiB at a time */
    char head[] = "malum-pi4 log 0000000000\n"; const u32 hn = sizeof head - 1; u32 room = logsize - hn, skip = 0, keep = len;
    for (u64 t = build_epoch + RD(cntpct_el0) / timer_hz, k = 23; k >= 14; k--, t /= 10) head[k] = '0' + t % 10;
    if (len > room) { keep = room / 4; skip = len - room; }                                          /* the start and the end matter most */
    while (done < logsize && c >= 2 && c < 0x0ffffff8) {
        for (u32 o = 0; o < per && done < logsize;) {
            u32 n = per - o < 0x4000 ? per - o : 0x4000;
            for (u32 i = 0; i < n; i++, done++) { u32 k = done - hn; if (done >= hn && k >= keep) k += skip; out[i] = done < hn ? head[done] : k < len ? log[k] : '\n'; }
            if (!rw(disk, 1, datalba + (c - 2) * spc + o / 512, out, n / 512)) return say("writing");
            o += n;
        }
        if (!rw(disk, 0, fatlba + c / 128, buf, 1)) return say("reading the FAT");
        c = le32(buf + c % 128 * 4) & 0x0fffffff;
    }
    static const u8 sync[10] = {0x35}; scsi(disk, sync, 10, 1, 0, 0);
    say("verifying"); if (!rw(disk, 0, datalba + (logclus - 2) * spc, buf, 1)) return 0;
    for (u32 i = 0; i < 512 - hn && i < keep; i++) if (buf[hn + i] != log[i]) return 0;
    return 1;
}

#ifndef USB_TEST
/* ---- the Pi 4's PCIe bridge and its VL805 USB controller ---- */
#define PCIE 0xfd500000ULL
#define WINDOW 0x600000000ULL                                                /* CPU address of the PCIe memory window */
#define BUS 0xf8000000u                                                      /* the same window seen from PCIe */
static int bridge(void) {
    probing = 1; ISB(); u32 v = MMIO(PCIE + 0x9210); __asm__ volatile("dsb sy\nisb"); int bad = probing == 2; probing = 0;
    if (bad) return say("no PCIe here");
    w32(PCIE + 0x9210, v | 3); wait_ms(2); w32(PCIE + 0x9210, r32(PCIE + 0x9210) & ~2u);
    w32(PCIE + 0x4204, r32(PCIE + 0x4204) & ~0x08000000u); wait_ms(2);
    w32(PCIE + 0x4008, (r32(PCIE + 0x4008) & 0x07cfffffu) | 17u << 27 | 0x3000);                     /* 4 GB inbound, 128-byte bursts */
    w32(PCIE + 0x4034, 17); w32(PCIE + 0x4038, 0);
    w32(PCIE + 0x402c, r32(PCIE + 0x402c) & ~31u); w32(PCIE + 0x403c, r32(PCIE + 0x403c) & ~31u);
    w32(PCIE + 0x4510, ~0u); w32(PCIE + 0x4508, ~0u);
    w32(PCIE + 0x9210, r32(PCIE + 0x9210) & ~1u); wait_ms(100);
    say("PCIe link down"); if (!UNTIL((r32(PCIE + 0x4068) & 0x30) == 0x30, 500)) return 0;
    w32(PCIE + 0x400c, BUS); w32(PCIE + 0x4010, 0);
    u32 mb = (u32)(WINDOW >> 20), end = mb + 63; w32(PCIE + 0x4070, (mb & 0xfff) << 4 | (end & 0xfff) << 20); w32(PCIE + 0x4080, mb >> 12); w32(PCIE + 0x4084, end >> 12);
    w32(PCIE + 0x43c, (r32(PCIE + 0x43c) & 0xff000000u) | 0x060400);
    w32(PCIE + 0x188, r32(PCIE + 0x188) & ~0xcu);                            /* little-endian inbound */
    w32(PCIE + 0x18, 0x00010100); w32(PCIE + 0x20, BUS >> 16 | (BUS + 0x3f00000) >> 16 << 16); w32(PCIE + 4, 6);
    w32(PCIE + 0x9000, 1 << 20); say("no USB controller on PCIe"); if (r32(PCIE + 0x8000) != 0x34831106) return 0;
    if (!r32(PCIE + 0x8050)) { board_xhci_firmware(); wait_ms(20); w32(PCIE + 0x9000, 1 << 20); }         /* newer boards: the firmware is in the GPU's hands */
    LOG("[usb] VL805"); logkv("firmware", r32(PCIE + 0x8050)); LOG("\n");
    w32(PCIE + 0x8010, BUS); w32(PCIE + 0x8014, 0); w32(PCIE + 0x8004, 6); return 1;
}
int usb_save(const u8 *log, u32 len) {
    if (disk && logclus) { if (usb_write(log, len)) return 1; LOG("[usb] reconnecting: "); LOG(step); logkv("event", lastcode); LOG("\n"); }
    if (bridge() && usb_start(WINDOW) && logclus && usb_write(log, len)) return 1;
    disk = 0; LOG("[usb] could not save the log: "); LOG(step); LOG("\n"); return 0;
}
/* The second partition, as macOS's disk. */
void copy64(u64 d, u64 s, u32 n) {                                    /* n: a multiple of 64 */
    u64 a, b, c, e; for (; n; n -= 32) __asm__ volatile("ldp %2, %3, [%1], #16\nldp %4, %5, [%1], #16\nstp %2, %3, [%0], #16\nstp %4, %5, [%0], #16" : "+r"(d), "+r"(s), "=&r"(a), "=&r"(b), "=&r"(c), "=&r"(e)::"memory");
}
u64 usb_disk(void) { if (!disk && !(bridge() && usb_start(WINDOW))) { LOG("[usb] no disk: "); LOG(step); LOG("\n"); return 0; } return p2 ? p2n : 0; }
int usb_rw(int write, u64 sector, u64 pa, u32 n) {
    if (!p2 || sector + n > p2n) return 0;
    while (n) {
        u32 k = n < 128 ? n : 128; if (!disk) return 0;
        if (write) copy64((u64)big, pa, k * 512);
        int ok = rw(disk, write, p2 + sector, big, k);
        if (!ok) { LOG("[usb] disk lost: "); LOG(step); logkv("event", lastcode); LOG(", reconnecting\n"); disk = 0; if (!bridge() || !usb_start(WINDOW) || !p2) return 0; if (write) copy64((u64)big, pa, k * 512); if (!rw(disk, write, p2 + sector, big, k)) return 0; }
        if (!write) copy64(pa, (u64)big, k * 512);
        n -= k; sector += k; pa += k * 512;
    }
    return 1;
}
/* For vdisk.c, which gathers the pieces of one request: up to 64 KiB through the transfer buffer in one command. On any
 * error it returns 0 and the caller takes the slow path, which also reconnects. */
u8 *usb_buf(void) { return big; }
int usb_rw_buf(int write, u64 sector, u32 n) { return p2 && disk && n && n <= 128 && sector + n <= p2n && rw(disk, write, p2 + sector, big, n); }
int usb_flush(void) { static const u8 sync[10] = {0x35}; return disk && scsi(disk, sync, 10, 1, 0, 0) != -1; }
#endif
