/* modules.h - module discovery and loading for Zag.
 *
 * Module resolution order for `import name;`:
 *   1. an already-loaded module (duplicate import is a no-op)
 *   2. the standard library: <stddir>/name/name.zag  (stddir is discovered
 *      relative to the zag executable)
 *   3. a local file module: <dir of main file>/name.zag
 * A module currently being loaded that is imported again is a circular
 * dependency and is rejected with a diagnostic.
 */
#ifndef ZAG_MODULES_H
#define ZAG_MODULES_H

#include "../common/common.h"
#include "../diagnostics/diag.h"
#include "../ast/ast.h"

typedef struct Module {
    const char *name;         /* e.g. "math" or "util" */
    bool done;                /* finished loading (sub-imports processed) */
    const char *path;         /* source path */
    Program *prog;            /* parsed program */
    FnDecl **fns;             /* all function declarations */
    size_t nfns;
    StructDecl **structs;
    size_t nstructs;
} Module;

typedef struct ModuleLoader {
    Arena *arena;
    Diag *diag;
    const char *main_dir;        /* directory of the main source file */
    char *std_dir;               /* discovered std directory (may be NULL) */
    Module **loaded;
    size_t nloaded;
    const char **loading;        /* import stack for cycle detection */
    size_t nloading;
} ModuleLoader;

ModuleLoader *mod_loader_create(Arena *arena, Diag *diag, const char *main_file);

/* Returns the loaded module, or NULL if it could not be resolved (diagnostic
 * is emitted). */
Module *mod_import(ModuleLoader *ml, const char *name, Loc loc);

/* std directory discovery: relative to the current executable and via the
 * ZAG_STD_DIR environment variable. Called by the loader on demand. */
const char *mod_find_std_dir(Arena *arena);

#endif /* ZAG_MODULES_H */
