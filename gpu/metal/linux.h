/* What Apple's <mach-o/loader.h> takes from other headers of the SDK, so that malum-metal/packaging/slice.cpp builds
 * on Linux: their include guards, and the three types it uses. */
#pragma once
#include <stdint.h>
#define _MACH_MACHINE_H_
#define _MACH_VM_PROT_H_
#define _MACH_MACHINE_THREAD_STATUS_H_
#define _ARCHITECTURE_BYTE_ORDER_H_
typedef int cpu_type_t, cpu_subtype_t, vm_prot_t;
#define CPU_TYPE_ARM64 0x0100000c
#define CPU_SUBTYPE_ARM64_ALL 0
#define CPU_SUBTYPE_ARM64E 2
#define CPU_SUBTYPE_PTRAUTH_ABI 0x80000000
