#pragma once
#include <pthread.h>
#define QOS_CLASS_UTILITY 0x11
static inline unsigned qos_class_self(void) { return 0; }
static inline int pthread_attr_set_qos_class_np(pthread_attr_t *a, unsigned c, int p) {
    (void)a; (void)c; (void)p;
    return 0;
}
