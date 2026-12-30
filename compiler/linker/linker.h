/* linker.h - native linking driver: toolchain discovery and link invocation. */
#ifndef ZAG_LINKER_H
#define ZAG_LINKER_H

#include "../common/common.h"
#include "../diagnostics/diag.h"

typedef struct LinkOptions {
    const char *obj_path;     /* object file to link          */
    const char *out_exe;      /* executable output path       */
    const char *triple;       /* target triple (LLVM form)     */
    bool is_native;           /* target == host               */
    const char *linker_hint;  /* optional user-specified linker */
} LinkOptions;

/* Discovers a usable host toolchain and links the program.
 * Returns the process exit status of the linker, or -1 on setup failure
 * (missing toolchain is reported through `diag`). */
int linker_link(Arena *arena, Diag *diag, const LinkOptions *opts);

/* Finds the C runtime sources for the zag executable. */
char **linker_find_runtime_sources(Arena *arena, size_t *count);

/* Runs a program without a shell. Returns its exit status, or -1 if the
 * process could not be started. `argv` must be NULL-terminated. */
int linker_run(char *const argv[]);

#endif /* ZAG_LINKER_H */
