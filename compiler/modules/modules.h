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

typedef struct CacheDB CacheDB;

typedef struct Module {
    const char *name;         /* e.g. "math" or "util" */
    bool done;                /* finished loading (sub-imports processed) */
    const char *path;         /* source path */
    Program *prog;            /* parsed program (NULL when restored from cache) */
    FnDecl **fns;             /* all function declarations */
    size_t nfns;
    size_t fns_cap;
    StructDecl **structs;
    size_t nstructs;
    size_t structs_cap;

    /* incremental-compilation state */
    bool is_root;             /* the file named on the command line */
    bool from_cache;          /* interface materialized from the cache */
    bool body_checked;        /* body checked during this run */
    bool body_cached;         /* cached body result is valid */
    uint64_t content_hash;
    uint64_t iface_hash;
    char **imports;           /* import names in declaration order */
    size_t nimports;
    uint64_t *import_hashes;  /* interface hashes of imports (cache check) */
    DiagEntry *cached_diags;  /* diagnostics recorded by a cached body check */
    size_t ncached_diags;
} Module;

typedef struct ModuleLoader {
    Arena *arena;
    Diag *diag;
    const char *main_dir;        /* directory of the main source file */
    char *std_dir;               /* discovered std directory (may be NULL) */
    Module **loaded;
    size_t nloaded;
    size_t loaded_cap;
    const char **loading;        /* import stack for cycle detection */
    size_t nloading;
    size_t loading_cap;
    StrMap loaded_map;           /* module name -> Module* */
    StrMap loading_map;          /* module name -> Module* (in progress) */
    CacheDB *cache;              /* NULL disables the persistent cache */
    bool use_cache;
    bool cache_failed;           /* set when a cache problem forces a fallback */
} ModuleLoader;

ModuleLoader *mod_loader_create(Arena *arena, Diag *diag, const char *main_file);

/* Returns the loaded module, or NULL if it could not be resolved (diagnostic
 * is emitted). */
Module *mod_import(ModuleLoader *ml, const char *name, Loc loc);

/* std directory discovery: relative to the current executable and via the
 * ZAG_STD_DIR environment variable. Called by the loader on demand. */
const char *mod_find_std_dir(Arena *arena);
/* Same lookup, plus a walk up from the root source file; use this when the
 * binary may live outside the source tree. */
const char *mod_find_std_dir_for(Arena *arena, const char *main_file);

#endif /* ZAG_MODULES_H */
