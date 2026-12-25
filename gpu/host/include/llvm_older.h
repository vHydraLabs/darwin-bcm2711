/* Malum is written for LLVM 23, which has separate opcodes for conditional and unconditional branches.
 * Distributions still ship older ones with a single `br`: tell them apart here. */
#pragma once
#include <llvm-c/Core.h>
#include <llvm/Config/llvm-config.h>
#if LLVM_VERSION_MAJOR < 23
#define LLVMUncondBr LLVMBr
#define LLVMCondBr ((LLVMOpcode)1000)
static inline LLVMOpcode malum_opcode(LLVMValueRef inst) {
    const LLVMOpcode op = LLVMGetInstructionOpcode(inst);
    return op == LLVMBr && LLVMIsConditional(inst) ? LLVMCondBr : op;
}
#define LLVMGetInstructionOpcode malum_opcode
#endif
