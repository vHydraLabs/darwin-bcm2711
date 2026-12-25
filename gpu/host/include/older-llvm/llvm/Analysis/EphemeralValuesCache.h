// LLVM 21 added this analysis and its inliner asks for it. LLVM 20's does not: an empty one to register.
#pragma once
#include "llvm/IR/PassManager.h"
namespace llvm {
struct EphemeralValuesAnalysis : AnalysisInfoMixin<EphemeralValuesAnalysis> {
    static inline AnalysisKey Key;
    struct Result {};
    Result run(Function &, FunctionAnalysisManager &) { return {}; }
};
} // namespace llvm
