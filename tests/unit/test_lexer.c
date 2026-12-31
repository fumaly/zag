/* tests/unit/test_lexer.c - lexer unit tests. */
#include "unit_test.h"
#include "types/types.h"
#include "lexer/lexer.h"
#include "diagnostics/diag.h"

typedef struct {
    Arena *arena;
    Diag *diag;
} LexCtx;

static TokList *lex_ok(const char *src) {
    static Arena *a = NULL;
    if (!a) a = arena_create();
    Diag *d = diag_create(a);
    return lex_source(a, "test.zag", src, strlen(src), d);
}

static void test_keywords(void) {
    TokList *t = lex_ok("fn let mut struct return if else while for in break continue defer unsafe import as true false");
    const char *expected[] = {"fn", "let", "mut", "struct", "return", "if", "else", "while", "for",
                              "in", "break", "continue", "defer", "unsafe", "import", "as", "true", "false"};
    UT_CHECK(t->count == 19); /* 18 keywords + EOF */
    for (int i = 0; i < 18; i++) {
        TokKind want = TOK_KW_FN;
        (void)want;
        UT_CHECK(t->toks[i].kind >= TOK_KW_FN && t->toks[i].kind <= TOK_KW_FALSE);
    }
}

static void test_identifiers(void) {
    TokList *t = lex_ok("abc _x my_var v2 xY_z123");
    UT_CHECK(t->count == 6); /* 5 idents + EOF */
    UT_CHECK(t->toks[0].kind == TOK_IDENT);
    UT_CHECK(t->toks[0].text_len == 3 && memcmp(t->toks[0].text, "abc", 3) == 0);
    UT_CHECK(t->toks[1].kind == TOK_IDENT && t->toks[1].text_len == 2);
    UT_CHECK(t->toks[4].kind == TOK_IDENT && t->toks[4].text_len == 7);
}

static void test_numbers(void) {
    TokList *t = lex_ok("42 0 0x1F 0b101 1_000 3.14 1e5");
    UT_CHECK(t->count == 8);
    UT_CHECK(t->toks[0].kind == TOK_INT && t->toks[0].v.ival == 42);
    UT_CHECK(t->toks[1].kind == TOK_INT && t->toks[1].v.ival == 0);
    UT_CHECK(t->toks[2].kind == TOK_INT && t->toks[2].v.ival == 0x1F);
    UT_CHECK(t->toks[3].kind == TOK_INT && t->toks[3].v.ival == 0b101);
    UT_CHECK(t->toks[4].kind == TOK_INT && t->toks[4].v.ival == 1000);
    UT_CHECK(t->toks[5].kind == TOK_FLOAT);
    UT_CHECK(t->toks[6].kind == TOK_FLOAT);
}

static void test_strings(void) {
    TokList *t = lex_ok("\"hello\" \"a\\nb\" \"\\x41\\x42\" \"quote:\\\"\"");
    UT_CHECK(t->count == 5);
    UT_CHECK(t->toks[0].kind == TOK_STRING);
    UT_CHECK(t->toks[0].v.str.len == 5);
    UT_CHECK_STR(t->toks[0].v.str.val, "hello");
    UT_CHECK(t->toks[1].v.str.len == 3);
    UT_CHECK(t->toks[1].v.str.val[1] == '\n');
    UT_CHECK_STR(t->toks[2].v.str.val, "AB");
    UT_CHECK_STR(t->toks[3].v.str.val, "quote:\"");

    /* UTF-8 content is preserved byte-exact */
    TokList *u = lex_ok("\"héllo\"");
    UT_CHECK(u->toks[0].v.str.len == 6); /* h + 2-byte é + llo */
}

static void test_operators(void) {
    TokList *t = lex_ok("+ - * / % == != < > <= >= && || ! & | ^ ~ << >> .. -> = += -=");
    TokKind want[] = {TOK_PLUS, TOK_MINUS, TOK_STAR, TOK_SLASH, TOK_PERCENT,
        TOK_EQEQ, TOK_NE, TOK_LT, TOK_GT, TOK_LE, TOK_GE,
        TOK_ANDAND, TOK_OROR, TOK_BANG, TOK_AMPERSAND, TOK_PIPE, TOK_CARET, TOK_TILDE,
        TOK_SHL, TOK_SHR, TOK_DOTDOT, TOK_ARROW, TOK_EQ, TOK_PLUSEQ, TOK_MINUSEQ};
    size_t n = sizeof want / sizeof want[0];
    UT_CHECK(t->count == n + 1);
    for (size_t i = 0; i < n; i++)
        UT_CHECK(t->toks[i].kind == want[i]);
}

static void test_comments(void) {
    TokList *t = lex_ok("a // line comment\n b /* block\n comment */ c");
    UT_CHECK(t->count == 4); /* a, b, c, EOF */
    UT_CHECK(t->toks[0].kind == TOK_IDENT);
    UT_CHECK(t->toks[1].kind == TOK_IDENT);
    UT_CHECK(t->toks[2].kind == TOK_IDENT);
}

static void test_locations(void) {
    TokList *t = lex_ok("a\n  bb\n    ccc");
    UT_CHECK(t->toks[0].loc.line == 1 && t->toks[0].loc.col == 1);
    UT_CHECK(t->toks[1].loc.line == 2 && t->toks[1].loc.col == 3);
    UT_CHECK(t->toks[2].loc.line == 3 && t->toks[2].loc.col == 5);
}

static void test_invalid(void) {
    Arena *a = arena_create();
    Diag *d = diag_create(a);
    TokList *t = lex_source(a, "bad.zag", "let x = @;", 11, d);
    UT_CHECK(diag_error_count(d) >= 1);
    (void)t;
    arena_destroy(a);
}

int main(void) {
    types_init(arena_create());
    test_keywords();
    test_identifiers();
    test_numbers();
    test_strings();
    test_operators();
    test_comments();
    test_locations();
    test_invalid();
    UT_SUMMARY();
}
