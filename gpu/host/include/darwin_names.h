/* Names that differ between Darwin's libc and glibc; included first in every C file of the host build. */
#pragma once
#define _CS_DARWIN_USER_CACHE_DIR 65538 /* confstr() does not know it here and returns 0, as intended */
#define st_mtimespec st_mtim
#ifndef __cplusplus
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdint.h>
#include <time.h>
#ifndef MALUM_TEST_OWN_PROGNAME
static inline const char *getprogname(void) { return program_invocation_short_name; }
#endif
static inline uint64_t clock_gettime_nsec_np(clockid_t c) {
    struct timespec t;
    clock_gettime(c, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
#define CLOCK_UPTIME_RAW CLOCK_MONOTONIC
#endif
