/* zir.h - Zag Intermediate Representation (ZIR).
 *
 * ZIR is a typed, register-based IR with basic blocks; it is deliberately
 * independent of LLVM: the LLVM backend lowers ZIR to LLVM IR. Values are
 * produced by instructions; locals are addressable slots. All memory comes
 * from an arena owned by the compilation.
 */
#ifndef ZAG_ZIR_H
#define ZAG_ZIR_H

#include "../common/common.h"
#include "../diagnostics/diag.h"
#include "../ast/ast.h"
#include "../types/types.h"
#include "../semantic/semantic.h"

typedef struct ZVal ZVal;
typedef struct ZLocal ZLocal;
typedef struct ZBlock ZBlock;
typedef struct ZInstr ZInstr;
typedef struct ZFunc ZFunc;
typedef struct ZModule ZModule;

/* a value: the result of one instruction */
struct ZVal {
    Type *ty;
    int id;                 /* for printing */
    ZInstr *def;           /* producing instruction */
    void *lowered;         /* backend: lowered LLVMValueRef cache */
};

/* an addressable local slot */
struct ZLocal {
    const char *name;       /* for dumps; hidden locals get synthetic names */
    Type *ty;
    int id;
    bool is_param;
    bool track_owned;       /* str local with a dynamic ownership bit */
    void *lowered;          /* backend: alloca slot cache */
    void *lowered_owned;    /* backend: i1 ownership-bit alloca */
};

typedef enum {
    ZI_CONST,      /* lit -> val                                */
    ZI_LOCALADDR,  /* local -> ptr val                          */
    ZI_LOAD,       /* addr val, type -> val                     */
    ZI_STORE,      /* addr val, val                             */
    ZI_BINOP,      /* op, a, b, type -> val                     */
    ZI_CMP,        /* op, a, b, operand type -> bool val        */
    ZI_NOT,        /* a -> bool                                 */
    ZI_BITNOT,     /* a -> integer (bitwise not)                */
    ZI_NEG,        /* a, type -> val                            */
    ZI_CALL,       /* callee (fn or builtin) + args -> val|void */
    ZI_CAST,       /* v, from, to -> val                        */
    ZI_FIELDADDR,  /* struct addr, field idx -> ptr val         */
    ZI_FIELDVAL,   /* struct value, field idx -> val            */
    ZI_INDEXADDR,  /* array addr, index val (bounds-checked)    */
    ZI_SLICE,      /* str val, lo, hi (bounds-checked) -> str   */
    ZI_STRLEN,     /* str val -> usize                          */
    ZI_OWN_SET,    /* set a str local's dynamic ownership bit    */
    ZI_MAKEAGG,    /* values -> struct/array value              */
    ZI_BR,         /* cond, then block, else block              */
    ZI_JMP,        /* block                                     */
    ZI_RET,        /* val?                                      */
    ZI_UNREACHABLE,
} ZOp;

typedef enum { ZLIT_INT, ZLIT_FLOAT, ZLIT_BOOL, ZLIT_STR } ZLitKind;

typedef struct {
    ZLitKind kind;
    uint64_t ival;      /* INT / BOOL */
    bool bneg;          /* INT: negative */
    double fval;        /* FLOAT */
    const char *bytes;  /* STR */
    size_t bytes_len;   /* STR */
} ZLit;

struct ZInstr {
    ZOp op;
    ZVal *result;       /* non-NULL for value-producing instructions */
    Type *ty;           /* type of the result (or operand for CMP) */
    Loc loc;            /* source location for diagnostics/traps */
    /* operands */
    ZVal *a, *b, *c;
    ZLocal *local;
    BinOp binop;
    ZLit lit;
    ZBlock *target, *else_target;   /* ZI_BR / ZI_JMP */
    /* calls */
    FnDecl *callee;     /* ZI_CALL with user/extern function */
    int builtin;        /* ZI_CALL with builtin id */
    Type *alloc_elem;   /* builtin alloc element type */
    PtrList args;       /* ZVal* list */
    /* aggregates */
    int index;          /* field index for FIELDADDR/FIELDVAL; also cast etc. */
    PtrList vals;       /* MAKEAGG components (ZVal*) */
    /* bounds check context */
    uint64_t arr_len;   /* INDEXADDR: static length */
    const char *file; int line;
    Type *from;         /* CAST source type */
    bool append_owned;  /* BINOP str: reuse/free the left buffer */
    ZLocal *owned_local;/* BINOP str: local whose ownership bit is used */
    bool own_value;     /* OWN_SET value */
};

struct ZBlock {
    int id;
    char label[32];
    PtrList instrs;
    bool terminated;
};

struct ZFunc {
    FnDecl *decl;
    const char *name;      /* pretty name */
    const char *symbol;     /* LLVM symbol */
    Type *ret;
    ZLocal **params;
    size_t nparams;
    PtrList locals;
    PtrList blocks;
    bool is_entry;
    ZBlock *entry;
    void *lowered_fn;      /* backend: LLVMValueRef of the function */
};

struct ZModule {
    PtrList funcs;
    Arena *arena;
};

/* Generates ZIR for every analyzed function with a body. */
ZModule *zir_gen_module(Arena *arena, Program *prog, ModuleLoader *mods, Diag *diag);

/* Textual dump (for `zag emit-zir`, an experimental debugging aid). */
char *zir_print_module(Arena *arena, ZModule *m);

const char *zirop_name(ZOp op);

#endif /* ZAG_ZIR_H */
