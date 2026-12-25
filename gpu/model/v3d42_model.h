/* A model of the Raspberry Pi 4's V3D 4.2, for testing drivers without one. It checks what a driver does to the
 * hardware (power, registers, MMU and its TLB, cache maintenance, interrupts, order) and really runs render lists
 * that load, clear and store tiles, and raster to UIF transfers. It has no QPUs: a binning list or a dispatch only
 * completes. Packets are read with Mesa's own descriptions of them, not with the driver's.
 *
 * It is written from the same public sources as the driver. That both agree does not prove that the chip does. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct v3d42_model {
    /* memory: what the CPU sees through its cache, what is in the DRAM, and what both held after the last
     * maintenance of a line, which tells dirty lines */
    uint64_t base, size;
    uint8_t *cpu, *dram, *synced;

    uint32_t hub[0x1000], core[0x1000];
    uint32_t grafx, asb_s, asb_m;
    bool on;
    struct {
        uint32_t page, entry;
    } tlb[256];
    unsigned tlb_next;

    /* ways to fail */
    bool clock_off;       /* the bridges never acknowledge */
    bool wrong_chip;      /* hub ident of something else */
    unsigned hang;        /* this many next jobs never finish */
    unsigned out_of_tiles; /* this many times the next binning job asks for memory */
    bool waiting_for_tiles;

    bool late; /* jobs do not seem finished before v3d42_model_finish */
    uint32_t late_core, late_hub;

    unsigned errors;      /* things no driver may do; each is printed */
    unsigned resets, renders, binnings, transfers, dispatches, faults;
    uint32_t last_dispatch[7];
};

void v3d42_model_init(struct v3d42_model *m, uint64_t base, uint64_t size);
void v3d42_model_free(struct v3d42_model *m);
/* registers by physical address; an access the bus would abort is an error and reads 0xdeadbeef */
uint32_t v3d42_model_read(struct v3d42_model *m, uint64_t address);
void v3d42_model_write(struct v3d42_model *m, uint64_t address, uint32_t value);
/* the interrupt line */
bool v3d42_model_irq(const struct v3d42_model *m);
void v3d42_model_finish(struct v3d42_model *m);
/* clean and invalidate the CPU's lines of [address, address + bytes) */
void v3d42_model_clean(struct v3d42_model *m, uint64_t address, uint64_t bytes);

#ifdef __cplusplus
}
#endif
