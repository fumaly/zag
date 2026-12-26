/* backend.h - LLVM C API backend: lowers ZIR to LLVM IR and object code. */
#ifndef ZAG_BACKEND_H
#define ZAG_BACKEND_H

#include "../common/common.h"
#include "../diagnostics/diag.h"
#include "../zir/zir.h"

typedef struct BackendOptions {
    int opt_level;          /* 0..3 */
    const char *triple;     /* LLVM target triple */
    const char *out_obj;     /* object file output path */
    const char *out_ir;      /* optional: write LLVM IR (.ll) text here */
    const char *module_name;/* module name for the LLVM module */
} BackendOptions;

/* Lowers `zir` to LLVM IR, verifies it, and emits an object file.
 * Returns 0 on success. Errors are reported through `diag`. */
int backend_compile(Arena *arena, ZModule *zir, Diag *diag, const BackendOptions *opts);

/* Returns the LLVM version string reported by the linked library. */
const char *backend_llvm_version(void);

#endif /* ZAG_BACKEND_H */
