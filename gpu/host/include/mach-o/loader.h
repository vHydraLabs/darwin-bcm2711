/* The driver reads its own image's UUID to key its shader cache. An ELF file has no Mach-O header, so dladdr()
 * finds this one, whose UUID never changes: the tests keep their caches in directories of their own. */
#pragma once
#include <dlfcn.h>
#include <stdint.h>
struct mach_header_64 { uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved; };
struct load_command { uint32_t cmd, cmdsize; };
struct uuid_command { uint32_t cmd, cmdsize; uint8_t uuid[16]; };
#define MH_MAGIC_64 0xfeedfacfu
#define LC_UUID 0x1bu
static const struct { struct mach_header_64 header; struct uuid_command uuid; } linux_test_image = {
    {.magic = MH_MAGIC_64, .ncmds = 1, .sizeofcmds = sizeof(struct uuid_command)},
    {LC_UUID, sizeof(struct uuid_command), "linux test build"},
};
#define dladdr(address, info) ((void)(address), (info)->dli_fbase = (void *)&linux_test_image, 1)
