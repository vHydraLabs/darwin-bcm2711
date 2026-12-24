/* Draw the start-up screen on Linux with made-up programs: screen_preview WIDTH HEIGHT OUT.ppm (built with user/screen.c) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define main screen_main
#define dprintf dprintf_
#define sysctl sysctl_
#include "../user/screen.c"
#undef main
const u8 kCFTypeDictionaryKeyCallBacks[1], kCFTypeDictionaryValueCallBacks[1]; const Ref kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfacePixelFormat;
void *CFDictionaryCreateMutable(Ref a, long b, const void *c, const void *d) { return 0; } void CFDictionarySetValue(void *a, Ref b, Ref c) {} Ref CFNumberCreate(Ref a, long b, const void *c) { return 0; }
void *IOSurfaceCreate(Ref a) { return 0; } int IOSurfaceLock(void *a, u32 b, u32 *c) { return 0; } int IOSurfaceUnlock(void *a, u32 b, u32 *c) { return 0; } void *IOSurfaceGetBaseAddress(void *a) { return 0; } u64 IOSurfaceGetBytesPerRow(void *a) { return 0; }
int IOMobileFramebufferGetMainDisplay(void **a) { return 1; } int IOMobileFramebufferGetSecondaryDisplay(void **a) { return 1; } int IOMobileFramebufferGetDisplaySize(void *a, Size *b) { return 1; } int IOMobileFramebufferSwapBegin(void *a, int *b) { return 1; }
int IOMobileFramebufferSwapSetLayer(void *a, int b, void *c, Rect d, Rect e, int f) { return 1; } int IOMobileFramebufferSwapEnd(void *a) { return 1; } int IOMobileFramebufferRequestPowerChange(void *a, int b) { return 1; }
int dprintf_(int a, const char *b, ...) { return 0; } u64 clock_gettime_nsec_np(int a) { return 83000000000; } int usleep(u32 a) { exit(0); }
int sysctlbyname(const char *n, void *o, u64 *l, void *a, u64 b) { if (!strcmp(n, "hw.memsize")) *(u64 *)o = 4096ull << 20; else strcpy(o, strstr(n, "product") ? "15.6.1" : "24G90"); return 0; }
int sysctl_(int *m, u32 c, void *o, u64 *l, void *a, u64 b) {
    static const char *t[] = {"launchd", "logd", "UserEventAgent", "fseventsd", "configd", "diskarbitrationd", "opendirectoryd", "powerd", "securityd", "notifyd", "cfprefsd", "distnoted"}; u32 n = 40;
    if (!o) { *l = n * KP; return 0; }
    memset(o, 0, n * KP); for (u32 i = 0; i < n; i++) { u8 *p = (u8 *)o + i * KP; *(int *)(p + KP_PID) = i * 3 + 1; strcpy((char *)p + KP_COMM, t[i % 12]); } *l = n * KP; return 0;
}
int main(int c, char **v) {
    W = atoi(v[1]); H = atoi(v[2]); row = W; k = W / 960 ? W / 960 : 1; wall = malloc((u64)W * H * 4); px = malloc((u64)W * H * 4); wallpaper(); list(); frame(1);
    FILE *f = fopen(v[3], "wb"); fprintf(f, "P6 %u %u 255\n", W, H); for (u64 i = 0; i < (u64)W * H; i++) { fputc(px[i] >> 16, f); fputc(px[i] >> 8, f); fputc(px[i], f); } return fclose(f);
}
