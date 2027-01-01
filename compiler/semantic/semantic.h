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
    Arena *scratch;      /* reset per function; holds transient scope maps */
    Diag *diag;
    Program *prog;
    ModuleLoader *mods;

    /* global symbol tables (across all loaded modules + main file) */
    FnDecl **fns;
    size_t nfns;
    size_t fns_cap;
    StructDecl **structs;
    size_t nstructs;
    size_t structs_cap;
    const char **modules;    /* imported module names */
    size_t nmodules;
    size_t modules_cap;
    StrMap fn_map;           /* qualname -> FnDecl* */
    StrMap struct_map;       /* name/qualname -> StructDecl* */
    StrMap module_map;       /* module name -> (void*)1 */

    /* per-function analysis state */
    FnDecl *cur_fn;
    const char *cur_module;   /* module whose body is being checked (NULL=root) */
    Scope *scope;
    bool in_unsafe;
    int loop_depth;
    bool needs_main;          /* set by driver: entry-point checking */
    bool ownership;           /* enable ownership/borrow checking */
    bool in_free;             /* resolving the argument of free() */
    PtrList borrowed;         /* VarSym* whose borrow flags are set */
    bool in_defer;            /* checking a deferred statement */
    bool in_assign_target;    /* resolving an assignment target */
} Sem;

/* Runs the full semantic analysis on the program (including imports).
 * Returns 0 if no errors were found. */
int sem_analyze(Arena *arena, Program *prog, ModuleLoader *mods, Diag *diag);

/* Incremental entry points (used by the cache-aware driver). */
Sem *sem_new(Arena *arena, Diag *diag, Program *prog, ModuleLoader *mods);
void sem_register_module(Sem *s, Module *m);
void sem_register_root(Sem *s, Module *m);
void sem_register_program(Sem *s, Program *p);
void sem_resolve_types(Sem *s);
/* Resolve the types of one registered module (incremental loading). */
void sem_resolve_module(Sem *s, Module *m);
/* Resolve types in a parsed AST that is only used for body checking (its
 * declarations were restored from the cache and are already registered). */
void sem_resolve_ast(Sem *s, Program *p);
void sem_validate_entry(Sem *s);
void sem_check_module_bodies(Sem *s, Module *m);
void sem_check_program_bodies(Sem *s, Program *p);

/* helpers usable by ZIR/backend */
FnDecl *sem_find_fn(Sem *s, const char *qualname);
StructDecl *sem_find_struct(Sem *s, const char *name);

#endif /* ZAG_SEMANTIC_H */
