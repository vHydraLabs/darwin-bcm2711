/* Print the V3D 4.2 instructions of the kernel driver's arithmetic test (malum-kext/v3d_diagnostics.hpp): an
 * addition and a multiplication on registers 4b..4b+3 for each of four banks. */
#include <stdio.h>
#include "broadcom/common/v3d_device_info.h"
#include "broadcom/qpu/qpu_disasm.h"
#include "broadcom/qpu/qpu_instr.h"

int main(void) {
    const struct v3d_device_info dev = {.ver = 42, .has_accumulators = true};
    for (unsigned bank = 0; bank < 4; ++bank) {
        const unsigned r = 4 * bank;
        struct v3d_qpu_instr in = {.type = V3D_QPU_INSTR_TYPE_ALU, .raddr_a = r, .raddr_b = r + 1};
        in.alu.add.op = V3D_QPU_A_FADD;
        in.alu.add.a.mux = in.alu.mul.a.mux = V3D_QPU_MUX_A;
        in.alu.add.b.mux = in.alu.mul.b.mux = V3D_QPU_MUX_B;
        in.alu.add.waddr = r;
        in.alu.mul.op = V3D_QPU_M_FMUL;
        in.alu.mul.waddr = r + 2;
        uint64_t code;
        if (!v3d_qpu_instr_pack(&dev, &in, &code)) return 1;
        printf("0x%016llx  %s\n", (unsigned long long)code, v3d_qpu_decode(&dev, &in));
    }
}
