#include <stdio.h>
#include <string.h>
#include "../el1/hw_crypt.c"
int main(void) { u8 iv[16], p[64], c[64], q[64]; for (int i = 0; i < 64; i++) { p[i] = i * 7; iv[i & 15] = i; }
    hw_crypt(1, iv, p, c, 64); hw_crypt(0, iv, q, c, 64); if (memcmp(p, q, 64)) { puts("roundtrip BAD"); return 1; }
    for (int i = 0; i < 64; i++) printf("%02x", c[i]); return 0; }
