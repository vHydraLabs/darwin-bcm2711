#pragma once
/* The virtio devices on the virtual PCIe bus (vdisk.c) and what the input devices (vinput.c) need of them. */
enum { VD_DISK, VD_KEYBOARD, VD_MOUSE, NVDEV };
typedef struct { u32 size, vec, on; u64 desc, avail, used; u16 last; } Vq;
int vq_ram(u64 a, u64 n);
Vq *vq_get(u32 dev, u32 q);                                                  /* 0 until the driver has set the queue up */
u32 vq_waiting(Vq *q);                                                       /* buffers offered and not taken yet */
u32 vq_next(Vq *q, u64 *addr, u32 *len, u32 *flags);                         /* take one: its head and first descriptor */
void vq_used(Vq *q, u32 head, u32 len);
void vq_interrupt(u32 dev, Vq *q);                                           /* unless the driver asked for none */
u64 vinput_config(u32 dev, u32 o, int wr, u32 n, u64 v);
void vinput_notify(u32 dev, u32 q); void vinput_reset(u32 dev); void vinput_tick(void); void vinput_debug(void);
