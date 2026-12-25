/* Read QPU programs ("name word word ..." per line, hexadecimal), decode every instruction with Mesa's
 * decoder for one V3D version, encode it again and compare, and print the disassembly.
 * Exit status 1 if an instruction does not decode, or does not come back as the same word. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "broadcom/common/v3d_device_info.h"
#include "broadcom/qpu/qpu_disasm.h"
#include "broadcom/qpu/qpu_instr.h"
#include "util/ralloc.h"

int main(int argc, char **argv) {
    static char line[1 << 20];
    struct v3d_device_info dev = {.ver = V3D_VERSION, .has_accumulators = V3D_VERSION < 71};
    const int quiet = argc > 1 && !strcmp(argv[1], "-q");
    unsigned programs = 0, total = 0, bad = 0;
    while (fgets(line, sizeof line, stdin)) {
        char *save = NULL, *name = strtok_r(line, " \n", &save), *word;
        if (!name) continue;
        if (!quiet) printf("%s:\n", name);
        unsigned n = 0, last_thrsw = 0;
        while ((word = strtok_r(NULL, " \n", &save))) {
            const uint64_t code = strtoull(word, NULL, 16);
            struct v3d_qpu_instr in;
            uint64_t again = 0;
            n++;
            if (code == 0) continue; /* padding after the last instruction */
            const char *text = "(does not decode)";
            if (!v3d_qpu_instr_unpack(&dev, code, &in) || !v3d_qpu_instr_pack(&dev, &in, &again)) bad++;
            else {
                text = v3d_qpu_decode(&dev, &in);
                if (again != code) {
                    bad++;
                    printf("  %s %u: 0x%016llx encodes as 0x%016llx\n", name, n - 1, (unsigned long long)code,
                           (unsigned long long)again);
                }
                if (in.sig.thrsw) last_thrsw = n;
            }
            if (!quiet) printf("  %3u  %016llx  %s\n", n - 1, (unsigned long long)code, text);
        }
        if (!last_thrsw) {
            printf("  %s never ends its thread\n", name);
            bad++;
        }
        programs++;
        total += n;
    }
    printf("V3D %d: %u programs, %u instructions decoded, %u bad\n", V3D_VERSION, programs, total, bad);
    return bad || !programs;
}
