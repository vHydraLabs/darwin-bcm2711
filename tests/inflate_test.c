/* Check el2/inflate.c against zlib's output: inflate_test < {u32 rawlen, u32 complen, comp, raw}... ; also flips bits and expects no crash. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../el2/inflate.c"
int main(void) {
    u32 h[2]; int n = 0, bad = 0, seen = 0;
    while (fread(h, 4, 2, stdin) == 2) {
        u8 *c = malloc(h[1] + 1), *r = malloc(h[0] + 1), *o = malloc(h[0] + 64);
        if (fread(c, 1, h[1], stdin) != h[1] || fread(r, 1, h[0], stdin) != h[0]) return 2;
        memset(o, 0xa5, h[0] + 64);
        if (inflate(c, h[1], o, h[0]) != h[0] || memcmp(o, r, h[0])) bad++;
        for (int k = 0; k < 8 && h[1]; k++) { u32 b = rand() % (h[1] * 8); c[b / 8] ^= 1 << (b & 7); inflate(c, h[1], o, h[0]); }
        for (int i = 0; i < 64; i++) if (o[h[0] + i] != 0xa5) seen++;
        n++; free(c); free(r); free(o);
    }
    printf("%d chunks, %d bad, %d writes out of bounds\n", n, bad, seen); return bad || seen;
}
