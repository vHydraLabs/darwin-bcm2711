/* Just enough of Darwin to compile Malum's user-space driver on Linux, for its offline tests. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef int kern_return_t;
typedef unsigned mach_port_t, mach_msg_type_number_t, natural_t;
typedef uint64_t mach_vm_address_t, mach_vm_size_t;
#define KERN_SUCCESS 0
static inline mach_port_t mach_task_self(void) { return 1; }
static inline uint64_t mach_absolute_time(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
typedef struct { uint32_t numer, denom; } mach_timebase_info_data_t;
static inline kern_return_t mach_timebase_info(mach_timebase_info_data_t *i) {
    i->numer = i->denom = 1;
    return KERN_SUCCESS;
}
