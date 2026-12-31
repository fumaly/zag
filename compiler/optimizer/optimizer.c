/* optimizer.c - LLVM optimization via the new pass manager C API
 * (LLVMRunPasses with "default<O1/O2/O3>" pipelines). */
#include "optimizer.h"

#include <llvm-c/Transforms/PassBuilder.h>
#include <llvm-c/Error.h>

#include "../llvm/llvm_dyn.h"

const char *optimizer_pass_string(int level) {
    switch (level) {
    case 0: return NULL;
    case 1: return "default<O1>";
    case 2: return "default<O2>";
    default: return "default<O3>";
    }
}

int optimizer_run(LLVMModuleRef mod, LLVMTargetMachineRef tm, int level, Diag *diag) {
    if (level <= 0) return 0;
    if (zag_llvm_ensure() != 0) {
        diag_error(diag, loc_make(NULL, 0, 0), "%s", zag_llvm_error());
        return 1;
    }   /* -O0: no optimization passes */
    const char *passes = optimizer_pass_string(level);
    if (!passes) return 0;

    /* Verifying the module after every pass is a debug aid that costs far
     * more than the passes themselves on large modules (measured 19x on a
     * 30k-line project). Opt in with ZAG_VERIFY_IR=1 when changing codegen. */
    const char *verify = getenv("ZAG_VERIFY_IR");
    bool verify_each = verify && verify[0] == '1' && verify[1] == '\0';

    LLVMPassBuilderOptionsRef opts = LLVMCreatePassBuilderOptions();
    LLVMPassBuilderOptionsSetVerifyEach(opts, verify_each ? 1 : 0);
    LLVMErrorRef err = LLVMRunPasses(mod, passes, tm, opts);
    LLVMDisposePassBuilderOptions(opts);
    if (err) {
        const char *msg = LLVMGetErrorMessage(err);
        diag_error(diag, loc_make(NULL, 0, 0), "LLVM optimization pipeline failed: %s", msg);
        /* LLVMConsumeError(err); -- GetErrorMessage consumed it */
        return 1;
    }
    return 0;
}
