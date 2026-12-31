/* llvm_dyn.h - optional lazy loading of the LLVM shared library.
 *
 * Why: linking libLLVM makes the dynamic loader map and relocate a ~120 MB
 * C++ library before main() runs. Measured on Linux/x86-64 that costs about
 * 8 ms of startup and 50 MB of resident memory even for `zag version`, and
 * `zag check` never calls LLVM at all. Resolving the C API entry points with
 * dlopen/dlsym on first use keeps those paths at libc cost.
 *
 * How: llvm_syms.h lists the entry points. llvm_dyn.c defines a function
 * pointer per entry point (typed with __typeof__ on the real prototype) and
 * fills them from the library; llvm_remap.h turns each API name into a macro
 * for that pointer, so call sites are unchanged.
 *
 * Consumers include this header (it pulls in the llvm-c headers itself) and
 * must call zag_llvm_ensure() before the first LLVM call.
 *
 * Builds without a GNU-compatible compiler (MSVC) or against a static LLVM
 * fall back to normal linking: ZAG_LLVM_DYNAMIC is undefined, this header
 * expands to nothing, and behaviour is the pre-0.0.4 one.
 */
#ifndef ZAG_LLVM_DYN_H
#define ZAG_LLVM_DYN_H

#include "../common/common.h"
#include "llvm_syms.h"

#if defined(ZAG_LLVM_DYNAMIC)

/* The pointer types are derived from the real prototypes, so every header
 * that declares one of the entry points must be visible here. */
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/ErrorHandling.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassBuilder.h>

#define ZAG_LLVM_DECL(name) extern __typeof__(&name) zag_llvm_##name;
ZAG_LLVM_FUNCS(ZAG_LLVM_DECL)
#undef ZAG_LLVM_DECL

/* Loads (once) the LLVM shared library and resolves every entry point.
 * Returns 0 on success, -1 on failure with a message in zag_llvm_error(). */
int zag_llvm_ensure(void);
const char *zag_llvm_error(void);
const char *zag_llvm_library_path(void);

#include "llvm_remap.h"

#else

static inline int zag_llvm_ensure(void) { return 0; }
static inline const char *zag_llvm_error(void) { return ""; }
static inline const char *zag_llvm_library_path(void) { return "(linked)"; }

#endif /* ZAG_LLVM_DYNAMIC */

#endif /* ZAG_LLVM_DYN_H */
