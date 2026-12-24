#include <stdio.h>
#include <string.h>
#include "../el1/sha1.c"
int main(void) { /* FIPS 180 "abc" */
    u32 h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0}, w[5] = {0xa9993e36, 0x4706816a, 0xba3e2571, 0x7850c26c, 0x9cd0d89d};
    unsigned char b[64] = "abc\x80"; b[63] = 24; sha1_compress(h, 1, b); int ok = !memcmp(h, w, 20); puts(ok ? "sha1 ok" : "sha1 BAD"); return !ok; }
