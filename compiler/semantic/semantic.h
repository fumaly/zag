/* semantic.h - symbol tables, scopes, and type checking for Zag. */
#ifndef ZAG_SEMANTIC_H
#define ZAG_SEMANTIC_H

#include "../common/common.h"
#include "../diagnostics/diag.h"
#include "../ast/ast.h"
#include "../types/types.h"
#include "../modules/modules.h"

typedef struct Scope Scope;

/* builtin (intrinsic) functions callable without an import */
enum {
    BI_NONE = 0,
    BI_PRINT,     /* print(value) -> void         */
    BI_LEN,       /* len(str) -> usize             */
    BI_ALLOC,     /* alloc(T, count) -> *mut T     */
    BI_FREE,      /* free(ptr-or-str) -> void      */
    BI_SIZEOF,    /* memory.size_of(T) -> usize (compile-time) */
};

typedef struct Sem {
    Arena *arena;
    Diag *diag;
    Program *prog;
    ModuleLoader *mods;

    /* global symbol tables (across all loaded modules + main file) */
    FnDecl **fns;
    size_t nfns;
    StructDecl **structs;
    size_t nstructs;
    const char **modules;    /* imported module names */
    size_t nmodules;

    /* per-function analysis state */
    FnDecl *cur_fn;
    Scope *scope;
    bool in_unsafe;
    int loop_depth;
    bool needs_main;          /* set by driver: entry-point checking */
} Sem;

/* Runs the full semantic analysis on the program (including imports).
 * Returns 0 if no errors were found. */
int sem_analyze(Arena *arena, Program *prog, ModuleLoader *mods, Diag *diag);

/* helpers usable by ZIR/backend */
FnDecl *sem_find_fn(Sem *s, const char *qualname);
StructDecl *sem_find_struct(Sem *s, const char *name);

#endif /* ZAG_SEMANTIC_H */
