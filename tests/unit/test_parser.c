/* tests/unit/test_parser.c - parser unit tests. */
#include "unit_test.h"
#include "lexer/lexer.h"
#include "parser/parser.h"
#include "diagnostics/diag.h"

static Program *parse_ok(const char *src) {
    static Arena *a = NULL;
    if (!a) { a = arena_create(); types_init(a); }
    Diag *d = diag_create(a);
    TokList *t = lex_source(a, "test.zag", src, strlen(src), d);
    if (diag_has_errors(d)) return NULL;
    return parse_tokens(a, t, "test.zag", NULL, d);
}

static Arena *p_arena(void) {
    static Arena *a = NULL;
    if (!a) { a = arena_create(); types_init(a); }
    return a;
}

static Diag *p_diag(const char *src) {
    static Arena *a = NULL;
    if (!a) { a = arena_create(); types_init(a); }
    Diag *d = diag_create(a);
    TokList *t = lex_source(a, "test.zag", src, strlen(src), d);
    parse_tokens(a, t, "test.zag", NULL, d);
    return d;
}

static void test_hello(void) {
    Program *p = parse_ok("fn main() -> i32 { print(\"Hello\"); return 0; }");
    UT_CHECK(p != NULL);
    UT_CHECK(p->ndecls == 1);
    if (p->ndecls == 1 && p->decls[0]->kind == DECL_FN) {
        FnDecl *fn = p->decls[0]->u.fn;
        UT_CHECK_STR(fn->name, "main");
        UT_CHECK(fn->nparams == 0);
        UT_CHECK(fn->ret == ty_i32());
        UT_CHECK(fn->body != NULL && fn->body->u.block.n == 2);
    } else {
        UT_CHECK(false);
    }
}

static void test_nested_expr(void) {
    Program *p = parse_ok("fn main() -> i32 { let x = ((1 + 2) * (3 - 4)) / 5; return 0; }");
    UT_CHECK(p != NULL && p->ndecls == 1);
}

static void test_precedence(void) {
    /* a + b * c parses as a + (b * c) */
    Program *p = parse_ok("fn f() -> i32 { return 1 + 2 * 3; }");
    UT_CHECK(p != NULL);
    FnDecl *fn = p->decls[0]->u.fn;
    Stmt *ret = fn->body->u.block.stmts[0];
    Expr *e = ret->u.ret_expr;
    UT_CHECK(e->kind == EX_BINARY && e->u.binary.op == BIN_ADD);
    UT_CHECK(e->u.binary.r->kind == EX_BINARY && e->u.binary.r->u.binary.op == BIN_MUL);
}

static void test_struct(void) {
    Program *p = parse_ok("struct P { x: i32, y: f64 } fn main() -> i32 { let p = P { x: 1, y: 2.0 }; return 0; }");
    UT_CHECK(p != NULL && p->ndecls == 2);
    UT_CHECK(p->decls[0]->kind == DECL_STRUCT);
    StructDecl *sd = p->decls[0]->u.st;
    UT_CHECK_STR(sd->name, "P");
    UT_CHECK(sd->nfields == 2);
}

static void test_control_flow(void) {
    Program *p = parse_ok(
        "fn main() -> i32 {"
        "  if true { } else if false { } else { }"
        "  while false { }"
        "  for i in 0..10 { }"
        "  return 0; }");
    UT_CHECK(p != NULL);
    FnDecl *fn = p->decls[0]->u.fn;
    UT_CHECK(fn->body->u.block.n == 4);
    UT_CHECK(fn->body->u.block.stmts[0]->kind == ST_IF);
    UT_CHECK(fn->body->u.block.stmts[0]->u.ifs.elseb->kind == ST_IF); /* else-if chain */
    UT_CHECK(fn->body->u.block.stmts[1]->kind == ST_WHILE);
    UT_CHECK(fn->body->u.block.stmts[2]->kind == ST_FOR);
}

static void test_types(void) {
    Program *p = parse_ok("fn f(p: *mut i32, a: [f32; 4]) -> *i32 { return &*p; }");
    UT_CHECK(p != NULL);
    FnDecl *fn = p->decls[0]->u.fn;
    UT_CHECK(fn->nparams == 2);
    UT_CHECK(fn->params[0]->ty->kind == TY_PTR && fn->params[0]->ty->ptr_mut);
    UT_CHECK(fn->params[1]->ty->kind == TY_ARRAY && fn->params[1]->ty->arr_len == 4);
}

static void test_invalid(void) {
    UT_CHECK(p_diag("fn main( {") != NULL);
    /* missing brace produces errors */
    Diag *d = p_diag("fn main() -> i32 { return 0;");
    UT_CHECK(diag_error_count(d) >= 1);
    Diag *d2 = p_diag("fn () -> i32 { }");
    UT_CHECK(diag_error_count(d2) >= 1);
}

int main(void) {
    test_hello();
    test_nested_expr();
    test_precedence();
    test_struct();
    test_control_flow();
    test_types();
    test_invalid();
    UT_SUMMARY();
}
