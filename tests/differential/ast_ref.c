/* ast_ref.c - reference implementation for parser differential testing.
 *
 * Lexes and parses one file with the Stage 0 C front end and prints a
 * normalized AST dump followed by the diagnostics the front end produced.
 * tests/differential/parser_diff.py compares this stream with the dump
 * produced by the Zag-written parser in compiler/selfhost/.
 *
 * Record format, one token per line so that neither side needs to format
 * several values on one line:
 *
 *   <kind>
 *   <flag>
 *   <num>
 *   <name>
 *   <text>
 *   ... child records ...
 *   end
 *
 * then, per diagnostic:
 *
 *   diag
 *   <error|warning>
 *   <line>
 *   <col>
 *   <message>
 *   <hint>
 *   diagend
 *
 * Every field is escaped so that a record never contains a raw newline.
 * Literal nodes carry the exact source text of the token; integer literals
 * also carry their value, so the comparison does not depend on literal
 * decoding.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/common.h"
#include "diagnostics/diag.h"
#include "lexer/lexer.h"
#include "parser/parser.h"
#include "ast/ast.h"

static FILE *out;
static Token *toks;
static size_t ntoks;
static const char *src_buf;
static size_t src_len;

/* The raw source slice of a string literal is not length-delimited: recover it
 * by scanning to the unescaped closing quote (same rule as lexer_ref.c). */
static size_t raw_text_len(const Token *t) {
    if (t->kind != TOK_STRING || !t->text) return t->text_len;
    size_t off = (size_t)(t->text - src_buf);
    if (off >= src_len) return 0;
    size_t i = off + 1;
    while (i < src_len) {
        if (src_buf[i] == '\n') break;
        if (src_buf[i] == '\\' && i + 1 < src_len) { i += 2; continue; }
        if (src_buf[i] == '"') { i++; break; }
        i++;
    }
    return i - off;
}

/* Escapes a byte string so that it never contains a raw newline. */
static void emit_escaped(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c > 32 && c < 127 && c != '\\') {
            fputc(c, out);
        } else {
            fprintf(out, "\\x%02x", c);
        }
    }
    fputc('\n', out);
}

static void emit_str(const char *s) {
    emit_escaped(s ? s : "", s ? strlen(s) : 0);
}

static void rec(const char *kind, int flag, long long num) {
    fputs(kind, out);
    fputc('\n', out);
    fprintf(out, "%d\n%lld\n", flag, num);
    fputs("\n\n", out);
}

static void rec_name(const char *kind, int flag, long long num, const char *name) {
    fputs(kind, out);
    fputc('\n', out);
    fprintf(out, "%d\n%lld\n", flag, num);
    emit_str(name);
    fputc('\n', out);
}

static void rec_text(const char *kind, int flag, long long num,
                     const char *text, size_t text_len) {
    fputs(kind, out);
    fputc('\n', out);
    fprintf(out, "%d\n%lld\n\n", flag, num);
    emit_escaped(text ? text : "", text ? text_len : 0);
}

static void end_node(void) { fputs("end\n", out); }

/* Literal source text: the AST stores the decoded value, so recover the token
 * text from the token stream by source position. */
static const Token *token_at(Loc loc, TokKind kind) {
    for (size_t i = 0; i < ntoks; i++) {
        if (toks[i].kind != kind) continue;
        if (toks[i].loc.line == loc.line && toks[i].loc.col == loc.col) return &toks[i];
    }
    /* A folded negative literal carries the '-' location: the literal token
     * itself is the next one. */
    for (size_t i = 0; i + 1 < ntoks; i++) {
        if (toks[i].kind != TOK_MINUS) continue;
        if (toks[i].loc.line != loc.line || toks[i].loc.col != loc.col) continue;
        if (toks[i + 1].kind == kind) return &toks[i + 1];
    }
    return NULL;
}

static void dump_expr(Expr *e, int depth);
static void dump_stmt(Stmt *s, int depth);

/* Type names as written in the source: the Zag parser records the spelling,
 * so the reference normalizes primitive types to the same spelling. */
static const char *prim_name(Type *t) {
    switch (t->kind) {
    case TY_VOID: return "void";
    case TY_BOOL: return "bool";
    case TY_STR: return "str";
    case TY_INT:
        if (t == ty_usize()) return "usize";
        if (t == ty_isize()) return "isize";
        switch (t->bits) {
        case 8: return t->is_signed ? "i8" : "u8";
        case 16: return t->is_signed ? "i16" : "u16";
        case 32: return t->is_signed ? "i32" : "u32";
        default: return t->is_signed ? "i64" : "u64";
        }
    case TY_FLOAT: return t->bits == 32 ? "f32" : "f64";
    default: return "?";
    }
}

static void dump_type(Type *t, int depth) {
    (void)depth;
    if (!t) { rec("none", 0, 0); end_node(); return; }
    switch (t->kind) {
    case TY_PTR:
        rec("ptr", t->ptr_mut ? 1 : 0, 0);
        dump_type(t->pointee, depth + 1);
        break;
    case TY_ARRAY:
        rec("array", 0, (long long)t->arr_len);
        dump_type(t->elem, depth + 1);
        break;
    case TY_STRUCT:
        rec_name("named", 0, 0, t->sdecl ? t->sdecl->name
                                         : (t->name_hint ? t->name_hint : "?"));
        break;
    default:
        rec_name("named", 0, 0, prim_name(t));
        break;
    }
    end_node();
}

static void dump_expr(Expr *e, int depth) {
    if (!e) { rec("none", 0, 0); end_node(); return; }
    switch (e->kind) {
    case EX_INT: {
        const Token *t = token_at(e->loc, TOK_INT);
        rec_text("int", e->u.intlit.neg ? 1 : 0, (long long)e->u.intlit.ival,
                 t ? t->text : "?", t ? raw_text_len(t) : 1);
        break;
    }
    case EX_FLOAT: {
        const Token *t = token_at(e->loc, TOK_FLOAT);
        rec_text("float", 0, 0, t ? t->text : "?", t ? raw_text_len(t) : 1);
        break;
    }
    case EX_STRING: {
        const Token *t = token_at(e->loc, TOK_STRING);
        rec_text("string", 0, 0, t ? t->text : "?", t ? raw_text_len(t) : 1);
        break;
    }
    case EX_BOOL:
        rec("bool", e->u.boollit.bval ? 1 : 0, 0);
        break;
    case EX_IDENT:
        rec_name("ident", 0, 0, e->u.ident.name);
        break;
    case EX_ARR_LIT:
        /* `[x; N]` stores N in nelems but only fills elems[0]. */
        if (e->repeat) {
            rec("arraylit", 1, (long long)e->u.arrlit.nelems);
            if (e->u.arrlit.nelems > 0) dump_expr(e->u.arrlit.elems[0], depth + 1);
        } else {
            rec("arraylit", 0, 0);
            for (size_t i = 0; i < e->u.arrlit.nelems; i++)
                dump_expr(e->u.arrlit.elems[i], depth + 1);
        }
        break;
    case EX_STRUCT_LIT:
        rec_name("structlit", 0, 0, e->u.structlit.struct_name);
        for (size_t i = 0; i < e->u.structlit.nfields; i++) {
            rec_name("fieldinit", 0, 0, e->u.structlit.fields[i]->name);
            dump_expr(e->u.structlit.fields[i]->val, depth + 1);
            end_node();
        }
        break;
    case EX_CALL:
        rec("call", 0, 0);
        dump_expr(e->u.call.callee, depth + 1);
        for (size_t i = 0; i < e->u.call.nargs; i++) dump_expr(e->u.call.args[i], depth + 1);
        break;
    case EX_INDEX:
        rec("index", 0, 0);
        dump_expr(e->u.index.base, depth + 1);
        dump_expr(e->u.index.index, depth + 1);
        break;
    case EX_SLICE:
        rec("slice", 0, 0);
        dump_expr(e->u.slice.base, depth + 1);
        dump_expr(e->u.slice.lo, depth + 1);
        dump_expr(e->u.slice.hi, depth + 1);
        break;
    case EX_FIELD:
        rec_name("field", 0, 0, e->u.field.name);
        dump_expr(e->u.field.base, depth + 1);
        break;
    case EX_CAST:
        rec("cast", 0, 0);
        dump_expr(e->u.cast.e, depth + 1);
        dump_type(e->u.cast.to, depth + 1);
        break;
    case EX_UNARY:
        rec_name("unary", 0, 0, unop_name(e->u.unary.op));
        dump_expr(e->u.unary.e, depth + 1);
        break;
    case EX_DEREF:
        rec("deref", 0, 0);
        dump_expr(e->u.deref, depth + 1);
        break;
    case EX_ADDR:
        rec("addr", e->u.addr.is_mut ? 1 : 0, 0);
        dump_expr(e->u.addr.e, depth + 1);
        break;
    case EX_BINARY:
        rec_name("binary", 0, 0, binop_name(e->u.binary.op));
        dump_expr(e->u.binary.l, depth + 1);
        dump_expr(e->u.binary.r, depth + 1);
        break;
    case EX_RANGE:
        rec("range", 0, 0);
        dump_expr(e->u.range.lo, depth + 1);
        dump_expr(e->u.range.hi, depth + 1);
        break;
    }
    end_node();
}

static void dump_stmt(Stmt *s, int depth) {
    if (!s) { rec("none", 0, 0); end_node(); return; }
    switch (s->kind) {
    case ST_VAR:
        rec_name("var", s->u.var.is_mut ? 1 : 0, 0, s->u.var.name);
        dump_type(s->u.var.ty, depth + 1);
        dump_expr(s->u.var.init, depth + 1);
        break;
    case ST_IF:
        rec("if", 0, 0);
        dump_expr(s->u.ifs.cond, depth + 1);
        dump_stmt(s->u.ifs.thenb, depth + 1);
        dump_stmt(s->u.ifs.elseb, depth + 1);
        break;
    case ST_WHILE:
        rec("while", 0, 0);
        dump_expr(s->u.whiles.cond, depth + 1);
        dump_stmt(s->u.whiles.body, depth + 1);
        break;
    case ST_FOR:
        rec_name("for", 0, 0, s->u.fors.varname);
        dump_expr(s->u.fors.lo, depth + 1);
        dump_expr(s->u.fors.hi, depth + 1);
        dump_stmt(s->u.fors.body, depth + 1);
        break;
    case ST_RETURN:
        rec("return", 0, 0);
        dump_expr(s->u.ret_expr, depth + 1);
        break;
    case ST_BREAK: rec("break", 0, 0); break;
    case ST_CONTINUE: rec("continue", 0, 0); break;
    case ST_DEFER:
        rec("defer", 0, 0);
        dump_stmt(s->u.defer_stmt, depth + 1);
        break;
    case ST_UNSAFE:
        rec("unsafe", 0, 0);
        dump_stmt(s->u.unsafe_block, depth + 1);
        break;
    case ST_BLOCK:
        rec("block", 0, 0);
        for (size_t i = 0; i < s->u.block.n; i++) dump_stmt(s->u.block.stmts[i], depth + 1);
        break;
    case ST_EXPR:
        rec("exprstmt", 0, 0);
        dump_expr(s->u.expr, depth + 1);
        break;
    case ST_ASSIGN:
        rec("assign", 0, 0);
        dump_expr(s->u.assign.target, depth + 1);
        dump_expr(s->u.assign.value, depth + 1);
        break;
    case ST_COMPOUND:
        rec_name("compound", 0, 0, binop_name(s->u.compound.op));
        dump_expr(s->u.compound.target, depth + 1);
        dump_expr(s->u.compound.value, depth + 1);
        break;
    }
    end_node();
}

static void dump_program(Program *p) {
    rec("program", 0, 0);
    for (size_t i = 0; i < p->ndecls; i++) {
        Decl *d = p->decls[i];
        switch (d->kind) {
        case DECL_IMPORT:
            rec_name("import", 0, 0, d->u.im->module);
            end_node();
            break;
        case DECL_STRUCT: {
            StructDecl *sd = d->u.st;
            rec_name("struct", 0, 0, sd->name);
            for (size_t j = 0; j < sd->nfields; j++) {
                rec_name("field", 0, 0, sd->fields[j]->name);
                dump_type(sd->fields[j]->ty, 1);
                end_node();
            }
            end_node();
            break;
        }
        case DECL_FN: {
            FnDecl *fd = d->u.fn;
            rec_name("fn", fd->is_extern ? 1 : 0, 0, fd->name);
            dump_type(fd->ret, 1);
            for (size_t j = 0; j < fd->nparams; j++) {
                rec_name("param", fd->params[j]->is_mut ? 1 : 0, 0, fd->params[j]->name);
                dump_type(fd->params[j]->ty, 1);
                end_node();
            }
            dump_stmt(fd->body, 1);
            end_node();
            break;
        }
        }
    }
    end_node();
}

/* Lexer diagnostics are the first `lex_count` entries: they are emitted as
 * their own record stream so the comparison can tell which stage reported
 * what. */
static void dump_diags(Diag *d, size_t lex_count, bool lexer_only) {
    size_t lo = lexer_only ? 0 : lex_count;
    size_t hi = lexer_only ? lex_count : d->count;
    for (size_t i = lo; i < hi; i++) {
        DiagEntry *e = &d->items[i];
        fputs(lexer_only ? "lexdiag\n" : "diag\n", out);
        fprintf(out, "%s\n%d\n%d\n", diag_kind_name(e->kind), e->loc.line, e->loc.col);
        if (!lexer_only) {
            emit_str(e->msg);
            emit_str(e->hint);
            fputs("diagend\n", out);
        } else {
            fputs("lexdiagend\n", out);
        }
    }
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: ast_ref <file.zag>\n");
        return 2;
    }
    out = stdout;
    Arena *a = arena_create();
    types_init(a);
    char *src = NULL;
    size_t len = 0;
    if (read_entire_file(a, argv[1], &src, &len) != 0) {
        fprintf(stderr, "ast_ref: cannot read %s\n", argv[1]);
        return 2;
    }
    Diag *d = diag_create(a);
    src_buf = src;
    src_len = len;
    TokList *t = lex_source(a, argv[1], src, len, d);
    toks = t->toks;
    ntoks = t->count;
    size_t lex_count = d->count;
    Program *p = parse_tokens(a, t, argv[1], NULL, d);
    dump_program(p);
    dump_diags(d, lex_count, true);
    dump_diags(d, lex_count, false);
    arena_destroy(a);
    return 0;
}
