/* ast.h - abstract syntax tree for Zag. */
#ifndef ZAG_AST_H
#define ZAG_AST_H

#include "../common/common.h"
#include "../diagnostics/diag.h"

typedef struct Type Type;

/* ------------------------------------------------------------------ */
/* Expressions                                                          */
/* ------------------------------------------------------------------ */

typedef enum {
    BIN_ADD, BIN_SUB, BIN_MUL, BIN_DIV, BIN_MOD,
    BIN_EQ, BIN_NE, BIN_LT, BIN_GT, BIN_LE, BIN_GE,
    BIN_AND, BIN_OR,
    BIN_BITAND, BIN_BITOR, BIN_BITXOR, BIN_SHL, BIN_SHR,
} BinOp;

typedef enum {
    EX_INT, EX_FLOAT, EX_BOOL, EX_STRING, EX_IDENT,
    EX_BINARY, EX_UNARY, EX_CALL, EX_INDEX, EX_SLICE,
    EX_FIELD, EX_STRUCT_LIT, EX_ARR_LIT, EX_CAST, EX_ADDR, EX_DEREF,
    EX_RANGE, EX_ASSIGN,          /* EX_ASSIGN used only as statements */
} ExprKind;

typedef enum { UN_NEG, UN_NOT, UN_BITNOT } UnOp;

typedef struct FieldInit {
    const char *name;
    Loc loc;
    struct Expr *val;
} FieldInit;

typedef struct Expr Expr;
struct Expr {
    ExprKind kind;
    Loc loc;
    Type *type;              /* filled by semantic analysis */
    bool is_lvalue;           /* expression can be assigned to / addressed */
    bool is_mut_lvalue;       /* lvalue refers to a mutable location */
    bool owns_value;          /* semantic: expression yields an owned value */
    bool append_owned;        /* `s = s + t`: reuse the left buffer */
    /* filled by semantic analysis */
    struct FnDecl *fn;        /* EX_CALL: resolved user/extern function */
    struct StructDecl *sdecl; /* EX_STRUCT_LIT: resolved struct */
    struct VarSym *sym;       /* EX_IDENT: resolved variable symbol */
    int builtin;              /* EX_CALL: builtin id (semantic.h BUILTIN_*) */
    struct FieldDecl *field;  /* EX_FIELD: resolved field declaration */
    struct Type *arrlit_elem; /* EX_ARR_LIT: element type */
    struct Type *alloc_elem;  /* EX_CALL alloc(T, n): element type */
    union {
        struct { uint64_t ival; bool neg; } intlit;
        struct { double fval; } floatlit;
        struct { bool bval; } boollit;
        struct { const char *str; size_t len; } strlit;
        struct { const char *name; } ident;
        struct { BinOp op; Expr *l, *r; } binary;
        struct { UnOp op; Expr *e; } unary;
        struct { Expr *callee; Expr **args; size_t nargs; } call;
        struct { Expr *base; Expr *index; } index;      /* EX_INDEX */
        struct { Expr *base; Expr *lo; Expr *hi; } slice; /* EX_SLICE */
        struct { Expr *base; const char *name; } field;   /* a.b */
        struct { const char *struct_name; FieldInit **fields; size_t nfields; } structlit;
        struct { Expr **elems; size_t nelems; bool repeat; size_t rep_count; } arrlit;
        struct { Expr *e; Type *to; } cast;
        struct { bool is_mut; Expr *e; } addr;
        Expr *deref;
        struct { Expr *lo, *hi; } range;
        struct { Expr *target; Expr *value; } assign;
    } u;
};

/* ------------------------------------------------------------------ */
/* Statements                                                           */
/* ------------------------------------------------------------------ */

typedef enum {
    ST_VAR, ST_EXPR, ST_ASSIGN, ST_COMPOUND,   /* ST_COMPOUND: +=, -=, ... */
    ST_IF, ST_WHILE, ST_FOR,
    ST_BREAK, ST_CONTINUE, ST_RETURN,
    ST_DEFER, ST_UNSAFE, ST_BLOCK,
} StmtKind;

typedef struct Stmt Stmt;
struct Stmt {
    StmtKind kind;
    Loc loc;
    union {
        struct { bool is_mut; const char *name; Type *ty; Expr *init; struct VarSym *sym; } var;
        Expr *expr;
        struct { Expr *target; Expr *value; } assign;
        struct { BinOp op; Expr *target; Expr *value; bool append_owned; } compound;   /* target op= value */
        struct { Expr *cond; Stmt *thenb; Stmt *elseb; } ifs;
        struct { Expr *cond; Stmt *body; } whiles;
        struct { const char *varname; Loc var_loc; Expr *lo, *hi; Stmt *body; struct VarSym *sym; } fors;
        Expr *ret_expr;
        Stmt *defer_stmt;
        Stmt *unsafe_block;
        struct { Stmt **stmts; size_t n; } block;
    } u;
};

/* ------------------------------------------------------------------ */
/* Declarations                                                         */
/* ------------------------------------------------------------------ */

typedef struct Param {
    const char *name;
    Loc loc;
    bool is_mut;
    Type *ty;
    struct VarSym *sym;        /* bound by semantic analysis */
} Param;

typedef struct FieldDecl {
    const char *name;
    Loc loc;
    Type *ty;
} FieldDecl;

typedef struct FnDecl {
    const char *name;          /* simple name, e.g. "add" */
    const char *qualname;      /* possibly module-qualified, e.g. "math.sqrt" */
    const char *symbol;        /* LLVM symbol, e.g. "zagfn_add" or "zag_math_sqrt" */
    Loc loc;
    bool is_extern;
    bool is_entry;              /* main */
    Param **params;
    size_t nparams;
    Type *ret;
    Stmt *body;                 /* NULL for extern */
    /* semantic-analysis bookkeeping */
    bool analyzed;
    bool returns_on_all_paths;
    /* ZIR cache */
    struct ZFunc *zfunc;
} FnDecl;

typedef struct StructDecl {
    const char *name;
    const char *qualname;      /* possibly module-qualified */
    Loc loc;
    FieldDecl **fields;
    size_t nfields;
    Type *sema_type;           /* resolved struct type */
    bool resolving;            /* cycle detection */
    bool resolved;             /* types of fields resolved */
} StructDecl;

typedef struct ImportDecl {
    const char *module;
    Loc loc;
} ImportDecl;

typedef enum { DECL_FN, DECL_STRUCT, DECL_IMPORT } DeclKind;

typedef struct Decl Decl;
struct Decl {
    DeclKind kind;
    Loc loc;
    union {
        FnDecl *fn;
        StructDecl *st;
        ImportDecl *im;
    } u;
};

typedef struct Program {
    const char *filename;      /* main source path (for diagnostics) */
    const char *module_name;   /* module name for this file; NULL/"main" for root */
    Decl **decls;
    size_t ndecls;
    size_t decls_cap;
    Arena *arena;
} Program;

/* constructors (all allocate from `arena`) */
Expr *expr_new(Arena *a, ExprKind kind, Loc loc);
Stmt *stmt_new(Arena *a, StmtKind kind, Loc loc);
Decl *decl_new(Arena *a, DeclKind kind, Loc loc);
Program *program_new(Arena *a, const char *filename, const char *module_name);

const char *binop_name(BinOp op);
const char *unop_name(UnOp op);
const char *expr_kind_name(ExprKind k);
const char *stmt_kind_name(StmtKind k);

/* Resolved variable symbol (created by semantic analysis). */
typedef struct VarSym {
    const char *name;
    Type *ty;
    bool is_mut;
    bool is_param;
    Loc loc;
    struct VarSym *shadowed;   /* previous symbol with the same name */
    struct ZLocal *zlocal;     /* bound during ZIR generation */
    /* ownership / borrow state (semantic analysis only) */
    bool owns;                 /* holds an owned heap allocation */
    bool freed;                /* explicitly freed */
    bool moved;                /* ownership transferred */
    bool deferred_free;        /* `defer free(x)` scheduled */
    bool mut_borrowed;         /* `&mut x` seen in the current statement */
    bool imm_borrowed;         /* `&x` seen in the current statement */
} VarSym;

#endif /* ZAG_AST_H */
