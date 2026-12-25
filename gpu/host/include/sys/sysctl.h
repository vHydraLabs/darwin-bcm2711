#pragma once
#include <stddef.h>
static inline int sysctlbyname(const char *n, void *o, size_t *l, const void *i, size_t s) {
    (void)n; (void)o; (void)l; (void)i; (void)s;
    return -1;
}
