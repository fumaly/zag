/* optimizer.h - LLVM optimization pipeline (new pass manager C API). */
#ifndef ZAG_OPTIMIZER_H
#define ZAG_OPTIMIZER_H

#include "../common/common.h"
#include "../diagnostics/diag.h"

#include <llvm-c/Core.h>
#include <llvm-c/TargetMachine.h>

/* Runs the LLVM pass pipeline for the requested level (0..3) on `mod`.
 * Level 0 runs nothing. Returns 0 on success; errors go to `diag`. */
int optimizer_run(LLVMModuleRef mod, LLVMTargetMachineRef tm, int level, Diag *diag);

const char *optimizer_pass_string(int level);

#endif /* ZAG_OPTIMIZER_H */
