/* IOKit's user-client calls. There is no GPU service on Linux: the tests that need one define these
 * functions themselves, and host/iokit_none.c answers "no such service" for the others. */
#pragma once
#include <mach/mach.h>

typedef mach_port_t io_object_t, io_service_t, io_connect_t;
typedef const void *CFDictionaryRef;
typedef void *CFMutableDictionaryRef;
typedef uint32_t IOOptionBits;
typedef kern_return_t IOReturn;
#define kIOMainPortDefault 0u
#define kIOReturnSuccess 0
#define kIOReturnError ((IOReturn)0xe00002bc)
#define kIOReturnNoMemory ((IOReturn)0xe00002bd)
#define kIOReturnBadArgument ((IOReturn)0xe00002c2)
#define kIOReturnUnsupported ((IOReturn)0xe00002c7)
#define kIOReturnIOError ((IOReturn)0xe00002ca)
#define kIOReturnBusy ((IOReturn)0xe00002d5)
#define kIOReturnTimeout ((IOReturn)0xe00002d6)
#define kIOReturnNotReady ((IOReturn)0xe00002d8)
#define kIOReturnNotFound ((IOReturn)0xe00002f0)
#define kIOMapAnywhere 1u
#define kIOMapCopybackCache 0x300u

CFMutableDictionaryRef IOServiceMatching(const char *name);
CFMutableDictionaryRef IOServiceNameMatching(const char *name);
io_service_t IOServiceGetMatchingService(mach_port_t port, CFDictionaryRef matching);
kern_return_t IOServiceOpen(io_service_t service, mach_port_t task, uint32_t type, io_connect_t *connect);
kern_return_t IOServiceClose(io_connect_t connect);
kern_return_t IOObjectRelease(io_object_t object);
kern_return_t IOConnectCallMethod(mach_port_t c, uint32_t sel, const uint64_t *in, uint32_t nin, const void *is,
                                  size_t nis, uint64_t *out, uint32_t *nout, void *os, size_t *nos);
kern_return_t IOConnectCallScalarMethod(mach_port_t c, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out,
                                        uint32_t *nout);
kern_return_t IOConnectCallStructMethod(mach_port_t c, uint32_t sel, const void *is, size_t nis, void *os, size_t *nos);
kern_return_t IOConnectMapMemory64(io_connect_t c, uint32_t type, mach_port_t task, mach_vm_address_t *addr,
                                   mach_vm_size_t *size, IOOptionBits options);
kern_return_t IOConnectUnmapMemory64(io_connect_t c, uint32_t type, mach_port_t task, mach_vm_address_t addr);
