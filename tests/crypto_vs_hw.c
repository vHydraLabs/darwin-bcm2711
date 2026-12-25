/* Compare the emulator with the CPU's own instructions (run under qemu-aarch64 -cpu max). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/mman.h>
#define MON_HOST_TEST
void puts_(const char *s) {}
#include "../el2/emul.c"
static Q V[32];
void qget(u64 n, void *b) { memcpy(b, &V[n], 16); }
void qput(u64 n, const void *b) { memcpy(&V[n], b, 16); }
u64 guest_va(u64 v, int w, int e, u32 *f) { return v; }
void inject_abort(Frame *f, u32 a, u32 b, u64 c, u64 d, u64 e) {}
int gic_sysreg(u32 k, int r, u64 *v) { return 0; } void mmu_tlbi(u32 a, u32 b, u32 c, u64 d) {} u64 mmu_at(u64 a, u32 b) { return 0; }
u64 mmu_sysreg_read(u32 r) { return 0; } void mmu_sysreg_write(u32 r, u64 v) {}
int main(void) {
    u32 (*code)[8] = mmap(0, 4096, 7, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); int bad = 0, n = 0;
    struct { u32 w, rm, ra; } ops[] = {{0x4e284800},{0x4e285800},{0x4e286800},{0x4e287800},{0x5e000000,1},{0x5e001000,1},{0x5e002000,1},{0x5e003000,1},{0x5e004000,1},{0x5e005000,1},{0x5e006000,1},
        {0x5e280800},{0x5e281800},{0x5e282800},{0x0ee0e000,1},{0x4ee0e000,1},{0xce608000,1},{0xce608400,1},{0xce608800,1},{0xcec08000},{0xce000000,1,1},{0xce200000,1,1},{0xce608c00,1},{0xce800000,1,2},{0x0e809400,1},{0x4e809400,1},{0x6e809400,1},{0x2e809400,1}};
    for (unsigned i = 0; i < sizeof ops / sizeof *ops; i++) for (int k = 0; k < 200; k++) {
        /* ldr q0..q3,[x0]; op v0,v1,v2(,v3); str q0,[x0]; ret */
        u32 w = ops[i].w | 1 << 5 | (ops[i].rm ? 2 << 16 : 0) | (ops[i].ra == 1 ? 3 << 10 : ops[i].ra == 2 ? (rand() & 63) << 10 : 0);
        u32 c[8] = {0xad400400, 0xad410c02, w, 0x3d800000, 0xd65f03c0}; memcpy(code[0], c, 32); __builtin___clear_cache((char *)code, (char *)code + 32);
        for (int j = 0; j < 4; j++) for (int b = 0; b < 16; b++) V[j].b[b] = rand() >> 7;
        Q hw[4]; memcpy(hw, V, 64); __asm__ volatile("mov x0, %0\n blr %1" ::"r"(hw), "r"(code) : "x0", "x30", "v0", "v1", "v2", "v3", "memory");
        int r = crypto(w); n++;
        if (r != 1 || memcmp(hw, V, 16)) { if (!k) printf("MISMATCH %08x r=%d\n", w, r); bad++; }
    }
    printf("%d cases, %d bad\n", n, bad); return bad != 0;
}
