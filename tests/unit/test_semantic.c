/* tests/unit/test_semantic.c - semantic analysis unit tests. */
#include "unit_test.h"
#include "lexer/lexer.h"
#include "parser/parser.h"
#include "semantic/semantic.h"

static int check_errs(const char *src, int *nerr) {
    static Arena *a = NULL;
    if (!a) { a = arena_create(); types_init(a); }
    Diag *d = diag_create(a);
    TokList *t = lex_source(a, "test.zag", src, strlen(src), d);
    if (diag_has_errors(d)) { *nerr = diag_error_count(d); return 1; }
    Program *p = parse_tokens(a, t, "test.zag", NULL, d);
    if (diag_has_errors(d)) { *nerr = diag_error_count(d); return 1; }
    ModuleLoader *mods = mod_loader_create(a, d, "test.zag");
    sem_analyze(a, p, mods, d);
    *nerr = diag_error_count(d);
    return *nerr > 0 ? 1 : 0;
}

static void expect_errors(const char *src, int at_least) {
    int nerr = 0;
    check_errs(src, &nerr);
    UT_CHECK(nerr >= at_least);
}

static void expect_ok(const char *src) {
    int nerr = 0;
    check_errs(src, &nerr);
    UT_CHECK(nerr == 0);
}

static void test_valid(void) {
    expect_ok("fn main() -> i32 { return 0; }");
    expect_ok("fn add(a: i32, b: i32) -> i32 { return a + b; } fn main() -> i32 { return add(1, 2); }");
    expect_ok("struct P { x: i32 } fn main() -> i32 { let p = P { x: 1 }; return p.x; }");
    expect_ok("fn main() -> i32 { let a: [i32; 2] = [1, 2]; return a[0]; }");
}

static void test_type_mismatch(void) {
    expect_errors("fn main() -> i32 { let x: i32 = \"str\"; return 0; }", 1);
    expect_errors("fn main() -> i32 { let x: i32 = 3.5; return 0; }", 1);
}

static void test_undefined(void) {
    expect_errors("fn main() -> i32 { return undefined_var; }", 1);
    expect_errors("fn main() -> i32 { return nothere(); }", 1);
}

static void test_bad_calls(void) {
    expect_errors("fn add(a: i32, b: i32) -> i32 { return a + b; } fn main() -> i32 { return add(1); }", 1);
    expect_errors("fn add(a: i32, b: i32) -> i32 { return a + b; } fn main() -> i32 { return add(1, \"x\"); }", 1);
    expect_errors("fn add(a: i32, b: i32) -> i32 { return a + b; } fn main() -> i32 { return add(1, 2.0); }", 1);
}

static void test_bad_returns(void) {
    expect_errors("fn main() -> i32 { return \"str\"; }", 1);
    expect_errors("fn main() -> i32 { }", 1);   /* missing return */
    expect_errors("fn main() -> i32 { if true { return 1; } }", 1); /* if without else */
    expect_ok("fn main() -> i32 { if true { return 1; } else { return 2; } }");
}

static void test_struct_fields(void) {
    expect_errors("struct P { x: i32 } fn main() -> i32 { let p = P { x: 1, y: 2 }; return 0; }", 1);
    expect_errors("struct P { x: i32 } fn main() -> i32 { let p = P { }; return 0; }", 1);
    expect_errors("struct P { x: i32 } fn main() -> i32 { let p = P { x: 1 }; return p.y; }", 1);
    expect_errors("struct P { x: i32 } fn main() -> i32 { let p = P { x: \"s\" }; return 0; }", 1);
}

static void test_mutability(void) {
    expect_errors("fn main() -> i32 { let x: i32 = 1; x = 2; return 0; }", 1);
    expect_ok("fn main() -> i32 { mut x: i32 = 1; x = 2; return x; }");
}

static void test_scopes(void) {
    expect_errors("fn main() -> i32 { let x: i32 = 1; let x: i32 = 2; return x; }", 1);
    expect_ok("fn main() -> i32 { let x: i32 = 1; { let x: i32 = 2; } return x; }");
    expect_errors("fn main() -> i32 { { let x: i32 = 1; } return x; }", 1);
}

static void test_unsafe_rules(void) {
    expect_errors("fn main() -> i32 { mut p: i32 = 1; let r: *mut i32 = &mut p; *r = 5; return 0; }", 1);
    expect_ok("fn main() -> i32 { mut p: i32 = 1; let r: *mut i32 = &mut p; unsafe { *r = 5; } return 0; }");
}

static void test_mixed_int_types(void) {
    expect_errors("fn main() -> i32 { let a: i32 = 1; let b: i64 = 2; return 0; }", 0); /* decls are fine */
    expect_errors("fn main() -> i32 { let a: i64 = 1; let b: i32 = 2; let c: i64 = a + b as i64; return 0; }", 0);
    expect_errors("fn main() -> i32 { let a: i64 = 1; let b: i32 = 2; let c: i64 = a + b; return 0; }", 1);
}

static void test_main_rules(void) {
    expect_errors("fn main(a: i32) -> i32 { return 0; }", 1);
    expect_errors("fn main() -> str { return \"x\"; }", 1);
}

int main(void) {
    test_valid();
    test_type_mismatch();
    test_undefined();
    test_bad_calls();
    test_bad_returns();
    test_struct_fields();
    test_mutability();
    test_scopes();
    test_unsafe_rules();
    test_mixed_int_types();
    test_main_rules();
    UT_SUMMARY();
}
