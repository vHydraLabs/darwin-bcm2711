/* Changes to Apple's user code (el2/emul.c): each entry changes only the page that has its words, and does nothing the second
 * time. Run under qemu-aarch64. */
#include <stdio.h>
#include <string.h>
#define MON_HOST_TEST
void puts_(const char *s) { fputs(s, stdout); }
#include "../el2/emul.c"
void qget(u64 n, void *b) {} void qput(u64 n, const void *b) {} u64 guest_va(u64 v, int w, int e, u32 *f) { return v; }
void inject_abort(Frame *f, u32 a, u32 b, u64 c, u64 d, u64 e) {} int gic_sysreg(u32 k, int r, u64 *v) { return 0; }
void mmu_tlbi(u32 a, u32 b, u32 c, u64 d) {} u64 mmu_at(u64 a, u32 b) { return 0; }
u64 mmu_sysreg_read(u32 r) { return 0; } void mmu_sysreg_write(u32 r, u64 v) {} void tramp_patch(u64 pc, u32 w) {}
int main(void) {
    static u32 a[1024], b[1024]; int bad = 0; u64 x0 = 7; unsigned n = sizeof upatch / sizeof *upatch;
    for (unsigned i = 0; i < 1024; i++) a[i] = 0xd503201f ^ i;
    memcpy(b, a, sizeof a); user_patches(a, 0, &x0); bad += memcmp(a, b, sizeof a) != 0;                       /* another page */
    for (unsigned i = 0; i < n; i++) for (unsigned j = 0; j < upatch[i].n; j++) { a[upatch[i].at / 4 + j] = upatch[i].from[j]; b[upatch[i].at / 4 + j] = upatch[i].to[j]; }
    user_patches(a, 0, &x0); bad += memcmp(a, b, sizeof a) != 0; user_patches(a, 0, &x0); bad += memcmp(a, b, sizeof a) != 0;
    bad += x0 != 7;
    for (unsigned i = 0; i < n; i++) if (upatch[i].ret) {                                              /* the call in flight */
        for (unsigned j = 0; j < upatch[i].n; j++) a[upatch[i].at / 4 + j] = upatch[i].from[j];
        x0 = upatch[i].x0; user_patches(a, upatch[i].ret, &x0); bad += x0 != upatch[i].new_x0;
    }
    printf("%u entries, %d bad\n", n, bad); return bad != 0;
}
