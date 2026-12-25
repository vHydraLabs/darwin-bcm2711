/* No GPU service here: every call fails the way it does on a Mac without the driver. Weak, so that a test
 * which plays the kernel itself wins. */
#include <IOKit/IOKitLib.h>
#define W __attribute__((weak))
W CFMutableDictionaryRef IOServiceMatching(const char *n) { return (void *)n; }
W CFMutableDictionaryRef IOServiceNameMatching(const char *n) { return (void *)n; }
W io_service_t IOServiceGetMatchingService(mach_port_t p, CFDictionaryRef m) { (void)p; (void)m; return 0; }
W kern_return_t IOServiceOpen(io_service_t s, mach_port_t t, uint32_t y, io_connect_t *c) {
    (void)s; (void)t; (void)y; *c = 0; return kIOReturnUnsupported; }
W kern_return_t IOServiceClose(io_connect_t c) { (void)c; return KERN_SUCCESS; }
W kern_return_t IOObjectRelease(io_object_t o) { (void)o; return KERN_SUCCESS; }
W kern_return_t IOConnectCallMethod(mach_port_t c, uint32_t s, const uint64_t *i, uint32_t ni, const void *is, size_t nis,
                                    uint64_t *o, uint32_t *no, void *os, size_t *nos) {
    (void)c; (void)s; (void)i; (void)ni; (void)is; (void)nis; (void)o; (void)no; (void)os; (void)nos;
    return kIOReturnUnsupported; }
W kern_return_t IOConnectCallScalarMethod(mach_port_t c, uint32_t s, const uint64_t *i, uint32_t ni, uint64_t *o,
                                          uint32_t *no) {
    return IOConnectCallMethod(c, s, i, ni, 0, 0, o, no, 0, 0); }
W kern_return_t IOConnectCallStructMethod(mach_port_t c, uint32_t s, const void *is, size_t nis, void *os, size_t *nos) {
    return IOConnectCallMethod(c, s, 0, 0, is, nis, 0, 0, os, nos); }
W kern_return_t IOConnectMapMemory64(io_connect_t c, uint32_t y, mach_port_t t, mach_vm_address_t *a, mach_vm_size_t *z,
                                     IOOptionBits o) {
    (void)c; (void)y; (void)t; (void)a; (void)z; (void)o; return kIOReturnUnsupported; }
W kern_return_t IOConnectUnmapMemory64(io_connect_t c, uint32_t y, mach_port_t t, mach_vm_address_t a) {
    (void)c; (void)y; (void)t; (void)a; return KERN_SUCCESS; }
