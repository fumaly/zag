/* ast.c - AST constructors and names. */
#include "ast.h"

Expr *expr_new(Arena *a, ExprKind kind, Loc loc) {
    Expr *e = (Expr *)arena_calloc(a, sizeof(Expr));
    e->kind = kind;
    e->loc = loc;
    return e;
}

Stmt *stmt_new(Arena *a, StmtKind kind, Loc loc) {
    Stmt *s = (Stmt *)arena_calloc(a, sizeof(Stmt));
    s->kind = kind;
    s->loc = loc;
    return s;
}

Decl *decl_new(Arena *a, DeclKind kind, Loc loc) {
    Decl *d = (Decl *)arena_calloc(a, sizeof(Decl));
    d->kind = kind;
    d->loc = loc;
    return d;
}

Program *program_new(Arena *a, const char *filename, const char *module_name) {
    Program *p = (Program *)arena_calloc(a, sizeof(Program));
    p->filename = filename;
    p->module_name = module_name;
    p->arena = a;
    return p;
}

const char *binop_name(BinOp op) {
    switch (op) {
    case BIN_ADD: return "+";
    case BIN_SUB: return "-";
    case BIN_MUL: return "*";
    case BIN_DIV: return "/";
    case BIN_MOD: return "%";
    case BIN_EQ: return "==";
    case BIN_NE: return "!=";
    case BIN_LT: return "<";
    case BIN_GT: return ">";
    case BIN_LE: return "<=";
    case BIN_GE: return ">=";
    case BIN_AND: return "&&";
    case BIN_OR: return "||";
    case BIN_BITAND: return "&";
    case BIN_BITOR: return "|";
    case BIN_BITXOR: return "^";
    case BIN_SHL: return "<<";
    case BIN_SHR: return ">>";
    }
    return "?";
}

const char *unop_name(UnOp op) {
    switch (op) {
    case UN_NEG: return "-";
    case UN_NOT: return "!";
    case UN_BITNOT: return "~";
    }
    return "?";
}

const char *expr_kind_name(ExprKind k) {
    switch (k) {
    case EX_INT: return "integer literal";
    case EX_FLOAT: return "float literal";
    case EX_BOOL: return "bool literal";
    case EX_STRING: return "string literal";
    case EX_IDENT: return "identifier";
    case EX_BINARY: return "binary expression";
    case EX_UNARY: return "unary expression";
    case EX_CALL: return "function call";
    case EX_INDEX: return "array index";
    case EX_SLICE: return "slice expression";
    case EX_FIELD: return "field access";
    case EX_STRUCT_LIT: return "struct literal";
    case EX_ARR_LIT: return "array literal";
    case EX_CAST: return "cast expression";
    case EX_ADDR: return "address-of expression";
    case EX_DEREF: return "pointer dereference";
    case EX_RANGE: return "range expression";
    case EX_ASSIGN: return "assignment";
    }
    return "?";
}

const char *stmt_kind_name(StmtKind k) {
    switch (k) {
    case ST_VAR: return "variable declaration";
    case ST_EXPR: return "expression statement";
    case ST_ASSIGN: return "assignment";
    case ST_COMPOUND: return "compound assignment";
    case ST_IF: return "if statement";
    case ST_WHILE: return "while statement";
    case ST_FOR: return "for statement";
    case ST_BREAK: return "break statement";
    case ST_CONTINUE: return "continue statement";
    case ST_RETURN: return "return statement";
    case ST_DEFER: return "defer statement";
    case ST_UNSAFE: return "unsafe block";
    case ST_BLOCK: return "block";
    }
    return "?";
}
