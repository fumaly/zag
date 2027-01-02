/* parser.c - recursive-descent parser for Zag. 
 *
 * Grammar (in spirit):
 *   program  := (import | struct | extern fn | fn)* EOF
 *   import   := 'import' IDENT ';'
 *   struct   := 'struct' IDENT '{' (IDENT ':' type ','?)* '}'
 *   fn       := 'extern'? 'fn' IDENT '(' params? ')' ('->' type)? block
 *   block    := '{' stmt* '}'
 *   stmt     := vardecl | if | while | for | return | defer | unsafe | block
 *             | 'break' ';' | 'continue' ';' | assignment | exprStmt
 *   expr     := precedence climbing; postfix: call, index, slice, field,
 *               'as' casts, struct literals
 *   type     := IDENT | '*' ('mut')? type | '[' type ';' INT ']'
 *
 * Struct literals are disallowed in positions where a '{' would be ambiguous
 * (if/while conditions, for-range bounds), mirroring Rust's rule; use
 * parentheses there.
 */
#include "parser.h"

typedef struct { const char *text; uint32_t len; char *interned; } InternSlot;

typedef struct {
    Token *toks;
    size_t count;
    size_t pos;
    Arena *arena;      /* declarations: kept for the whole compilation */
    Arena *body;       /* statements/expressions: may be released per module */
    Diag *diag;
    const char *filename;
    const char *module_name;
    Program *prog;
    bool no_struct_lit;   /* true while parsing if/while conditions etc. */
    bool headers_only;    /* skip function bodies, record their token index */
    InternSlot icache[64];/* recent identifier interning results */
} Parser;

static Token *cur(Parser *p) { return &p->toks[p->pos]; }
static Token *prev(Parser *p) { return &p->toks[p->pos - 1]; }
static Token *advance(Parser *p) { return &p->toks[p->pos++]; }
static bool check(Parser *p, TokKind k) { return cur(p)->kind == k; }
static bool check2(Parser *p, TokKind k) { return p->pos + 1 < p->count && p->toks[p->pos + 1].kind == k; }

static bool match(Parser *p, TokKind k) {
    if (check(p, k)) { advance(p); return true; }
    return false;
}

/* error recovery: skip tokens until one of the stop kinds */
static void synchronize(Parser *p, const TokKind *stops, size_t nstops) {
    while (!check(p, TOK_EOF)) {
        for (size_t i = 0; i < nstops; i++)
            if (cur(p)->kind == stops[i]) return;
        advance(p);
    }
}

/* Two-phase parsing: skip a balanced '{ ... }' without building statements.
 * Braces only appear as tokens, never inside a string, so counting is exact. */
static void skip_block_tokens(Parser *p, Token *lbrace) {
    if (!check(p, TOK_LBRACE)) {
        diag_error(p->diag, lbrace->loc, "expected '{' to begin function body, found %s",
                   tok_kind_name(lbrace->kind));
        return;
    }
    int depth = 0;
    for (;;) {
        TokKind k = cur(p)->kind;
        if (k == TOK_EOF) return;
        advance(p);
        if (k == TOK_LBRACE) depth++;
        else if (k == TOK_RBRACE && --depth == 0) return;
    }
}

static void prog_add_decl(Parser *p, Decl *d) {
    Program *prog = p->prog;
    if (prog->ndecls == prog->decls_cap) {
        size_t ncap = prog->decls_cap ? prog->decls_cap * 2 : 16;
        Decl **nd = (Decl **)arena_alloc(p->arena, ncap * sizeof(Decl *));
        if (prog->ndecls) memcpy(nd, prog->decls, prog->ndecls * sizeof(Decl *));
        prog->decls = nd;
        prog->decls_cap = ncap;
    }
    prog->decls[prog->ndecls++] = d;
}

/* Identifiers repeat heavily (the same names across functions and lines).
 * A tiny direct-mapped cache skips the hash and probe for those repeats. */
static char *intern_text(Parser *p, const char *s, size_t n) {
    if (n == 0) return arena_intern(p->arena, s, 0);
    size_t idx = (n * 7 + (unsigned char)s[0] * 31 + (unsigned char)s[n - 1]) & 63;
    InternSlot *slot = &p->icache[idx];
    if (slot->text && slot->len == n && !memcmp(slot->text, s, n))
        return slot->interned;
    char *v = arena_intern(p->arena, s, n);
    slot->text = s;
    slot->len = (uint32_t)n;
    slot->interned = v;
    return v;
}

static char *ident_text(Parser *p, Token *t) {
    if (t->kind != TOK_IDENT) {
        diag_error(p->diag, t->loc, "expected identifier, found %s", tok_kind_name(t->kind));
        return NULL;
    }
    return intern_text(p, t->text, t->text_len);
}

/* ------------------------------------------------------------------ */
/* Types                                                                */
/* ------------------------------------------------------------------ */

static Type *parse_type(Parser *p) {
    Token *t = cur(p);
    if (t->kind == TOK_IDENT) {
        advance(p);
        char *name = intern_text(p, t->text, t->text_len);
        /* qualified type name `module.Type`: resolved by qualified name in
         * semantic analysis, exactly like a local struct name */
        if (check(p, TOK_DOT) && check2(p, TOK_IDENT)) {
            advance(p); /* '.' */
            Token *nt = advance(p);
            Type *q = (Type *)arena_calloc(p->arena, sizeof(Type));
            q->kind = TY_STRUCT;
            q->sdecl = NULL;
            q->name_hint = arena_sprintf(p->arena, "%s.%s", name,
                                         intern_text(p, nt->text, nt->text_len));
            q->loc_hint = t->loc;
            return q;
        }
        Type *prim = type_from_name(p->arena, name);
        if (prim) return prim;
        /* named (struct) type; resolved during semantic analysis */
        Type *t2 = (Type *)arena_calloc(p->arena, sizeof(Type));
        t2->kind = TY_STRUCT;
        t2->sdecl = NULL;          /* NULL = unresolved named type */
        t2->name_hint = name;
        t2->loc_hint = t->loc;
        return t2;
    }
    if (t->kind == TOK_STAR) {
        advance(p);
        bool is_mut = false;
        if (check(p, TOK_KW_MUT)) { advance(p); is_mut = true; }
        Type *pointee = parse_type(p);
        if (!pointee) return NULL;
        return ty_ptr(p->arena, pointee, is_mut);
    }
    if (t->kind == TOK_LBRACKET) {
        advance(p);
        Type *elem = parse_type(p);
        if (!elem) return NULL;
        if (!match(p, TOK_SEMI)) {
            diag_error(p->diag, cur(p)->loc, "expected ';' between array element type and length");
            return NULL;
        }
        Token *len = cur(p);
        if (!match(p, TOK_INT)) {
            diag_error(p->diag, cur(p)->loc, "expected array length (integer literal), found %s",
                       tok_kind_name(cur(p)->kind));
            return NULL;
        }
        if (len->v.ival == 0) {
            diag_error(p->diag, len->loc, "array length must be at least 1");
        }
        if (!match(p, TOK_RBRACKET)) {
            diag_error(p->diag, cur(p)->loc, "expected ']' to close array type, found %s",
                       tok_kind_name(cur(p)->kind));
            return NULL;
        }
        return ty_array(p->arena, elem, len->v.ival);
    }
    diag_error(p->diag, t->loc, "expected a type, found %s", tok_kind_name(t->kind));
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Expressions (precedence climbing)                                    */
/* ------------------------------------------------------------------ */

static int bin_prec(TokKind k) {
    switch (k) {
    case TOK_OROR:   return 1;
    case TOK_ANDAND: return 2;
    case TOK_PIPE:   return 3;
    case TOK_CARET:  return 4;
    case TOK_AMPERSAND: return 5;
    case TOK_EQEQ: case TOK_NE: return 6;
    case TOK_LT: case TOK_GT: case TOK_LE: case TOK_GE: return 7;
    case TOK_SHL: case TOK_SHR: return 8;
    case TOK_PLUS: case TOK_MINUS: return 9;
    case TOK_STAR: case TOK_SLASH: case TOK_PERCENT: return 10;
    default: return 0;
    }
}

static BinOp bin_from_tok(TokKind k) {
    switch (k) {
    case TOK_PLUS: return BIN_ADD;
    case TOK_MINUS: return BIN_SUB;
    case TOK_STAR: return BIN_MUL;
    case TOK_SLASH: return BIN_DIV;
    case TOK_PERCENT: return BIN_MOD;
    case TOK_EQEQ: return BIN_EQ;
    case TOK_NE: return BIN_NE;
    case TOK_LT: return BIN_LT;
    case TOK_GT: return BIN_GT;
    case TOK_LE: return BIN_LE;
    case TOK_GE: return BIN_GE;
    case TOK_ANDAND: return BIN_AND;
    case TOK_OROR: return BIN_OR;
    case TOK_AMPERSAND: return BIN_BITAND;
    case TOK_PIPE: return BIN_BITOR;
    case TOK_CARET: return BIN_BITXOR;
    case TOK_SHL: return BIN_SHL;
    case TOK_SHR: return BIN_SHR;
    default: return BIN_ADD;
    }
}

static Expr *parse_expr(Parser *p);
static Stmt *parse_stmt(Parser *p);
static Stmt *parse_block_stmts(Parser *p, const char *ctx);

static Expr *parse_primary(Parser *p) {
    Token *t = cur(p);
    switch (t->kind) {
    case TOK_INT: {
        advance(p);
        Expr *e = expr_new(p->body, EX_INT, t->loc);
        e->u.intlit.ival = t->v.ival;
        e->u.intlit.neg = false;
        return e;
    }
    case TOK_FLOAT: {
        advance(p);
        Expr *e = expr_new(p->body, EX_FLOAT, t->loc);
        e->u.floatlit.fval = t->v.fval;
        return e;
    }
    case TOK_STRING: {
        advance(p);
        Expr *e = expr_new(p->body, EX_STRING, t->loc);
        /* token buffers may live in a temporary lexer arena */
        e->u.strlit.str = arena_memdup(p->body, t->v.sval ? t->v.sval : "", t->text_len + 1);
        e->u.strlit.len = t->text_len;
        return e;
    }
    case TOK_KW_TRUE: case TOK_KW_FALSE: {
        advance(p);
        Expr *e = expr_new(p->body, EX_BOOL, t->loc);
        e->u.boollit.bval = t->kind == TOK_KW_TRUE;
        return e;
    }
    case TOK_IDENT: {
        advance(p);
        Expr *e = expr_new(p->body, EX_IDENT, t->loc);
        e->u.ident.name = intern_text(p, t->text, t->text_len);
        return e;
    }
    case TOK_LPAREN: {
        advance(p);
        Expr *inner = parse_expr(p);
        if (!match(p, TOK_RPAREN))
            diag_error(p->diag, cur(p)->loc, "expected ')' to close parenthesized expression");
        return inner;
    }
    case TOK_LBRACKET: {
        /* array literal: [expr, expr, ...] or repeat literal [expr; N] */
        advance(p);
        PtrList elems; ptrlist_init(&elems, p->body);
        Expr *first = NULL;
        if (!check(p, TOK_RBRACKET)) {
            first = parse_expr(p);
            if (first) ptrlist_push(&elems, first);
        }
        if (check(p, TOK_SEMI)) {
            /* repeat literal: [value; count] */
            advance(p);
            Token *len = cur(p);
            if (!match(p, TOK_INT)) {
                diag_error(p->diag, len->loc,
                           "expected an integer repeat count after ';', found %s", tok_kind_name(len->kind));
                return NULL;
            }
            if (len->v.ival == 0) {
                diag_error(p->diag, len->loc, "array repeat count must be at least 1");
            }
            if (!match(p, TOK_RBRACKET))
                diag_error(p->diag, cur(p)->loc, "expected ']' to close array literal");
            if (!first) return NULL;
            Expr *e = expr_new(p->body, EX_ARR_LIT, t->loc);
            e->u.arrlit.elems = (Expr **)elems.items;
            e->u.arrlit.nelems = len->v.ival;
            e->repeat = true;
            return e;
        }
        if (first) {
            while (match(p, TOK_COMMA)) {
                Expr *el = parse_expr(p);
                if (el) ptrlist_push(&elems, el);
            }
        }
        if (!match(p, TOK_RBRACKET))
            diag_error(p->diag, cur(p)->loc, "expected ']' to close array literal, found %s",
                       tok_kind_name(cur(p)->kind));
        Expr *e = expr_new(p->body, EX_ARR_LIT, t->loc);
        e->u.arrlit.elems = (Expr **)elems.items;
        e->u.arrlit.nelems = elems.count;
        return e;
    }
    default:
        diag_error(p->diag, t->loc, "expected an expression, found %s", tok_kind_name(t->kind));
        return NULL;
    }
}

/* struct literal: base is an identifier (possibly module-qualified via field
 * access) followed by '{' field ':' expr ... '}' */
static Expr *parse_struct_literal(Parser *p, Expr *base, Token *lbrace) {
    const char *name = NULL;
    if (base->kind == EX_IDENT) {
        name = base->u.ident.name;
    } else if (base->kind == EX_FIELD && base->u.field.base->kind == EX_IDENT) {
        StrBuf sb; sb_init(&sb, p->body);
        sb_printf(&sb, "%s.%s", base->u.field.base->u.ident.name, base->u.field.name);
        name = arena_strdup(p->body, sb_cstr(&sb));
    } else {
        diag_error(p->diag, lbrace->loc, "invalid struct literal base expression");
        return NULL;
    }

    PtrList fields; ptrlist_init(&fields, p->body);
    if (!check(p, TOK_RBRACE)) {
        do {
            Token *fname_tok = cur(p);
            char *fname = ident_text(p, fname_tok);
            if (!fname) {
                static const TokKind stops[] = { TOK_COMMA, TOK_RBRACE, TOK_EOF };
                synchronize(p, stops, 3);
                match(p, TOK_COMMA);
                continue;
            }
            advance(p);
            if (!match(p, TOK_COLON)) {
                diag_error(p->diag, cur(p)->loc, "expected ':' after field name in struct literal");
                static const TokKind stops[] = { TOK_COMMA, TOK_RBRACE, TOK_EOF };
                synchronize(p, stops, 3);
                match(p, TOK_COMMA);
                continue;
            }
            Expr *val = parse_expr(p);
            if (!val) continue;
            FieldInit *fi = (FieldInit *)arena_calloc(p->body, sizeof(FieldInit));
            fi->name = fname;
            fi->loc = fname_tok->loc;
            fi->val = val;
            ptrlist_push(&fields, fi);
        } while (match(p, TOK_COMMA));
    }
    if (!match(p, TOK_RBRACE))
        diag_error(p->diag, cur(p)->loc, "expected '}' to close struct literal, found %s",
                   tok_kind_name(cur(p)->kind));

    Expr *e = expr_new(p->body, EX_STRUCT_LIT, base->loc);
    e->u.structlit.struct_name = name;
    e->u.structlit.fields = (FieldInit **)fields.items;
    e->u.structlit.nfields = fields.count;
    return e;
}

/* postfix: call, index, slice, field access, 'as' casts, struct literals */
static Expr *parse_postfix(Parser *p) {
    Expr *e = parse_primary(p);
    if (!e) return NULL;
    for (;;) {
        Token *t = cur(p);
        if (t->kind == TOK_LPAREN) {
            advance(p);
            Expr **args = NULL;
            size_t nargs = 0, argcap = 0;
            if (!check(p, TOK_RPAREN)) {
                do {
                    Expr *a = parse_expr(p);
                    if (a) {
                        if (nargs == argcap) {
                            size_t ncap = argcap ? argcap * 2 : 4;
                            Expr **na = (Expr **)arena_alloc(p->body, ncap * sizeof(Expr *));
                            if (nargs) memcpy(na, args, nargs * sizeof(Expr *));
                            args = na;
                            argcap = ncap;
                        }
                        args[nargs++] = a;
                    }
                } while (match(p, TOK_COMMA));
            }
            if (!match(p, TOK_RPAREN))
                diag_error(p->diag, cur(p)->loc, "expected ')' to close call arguments");
            Expr *c = expr_new(p->body, EX_CALL, t->loc);
            c->u.call.callee = e;
            c->u.call.args = args;
            c->u.call.nargs = nargs;
            e = c;
            continue;
        }
        if (t->kind == TOK_LBRACKET) {
            advance(p);
            Expr *idx1 = parse_expr(p);
            if (check(p, TOK_DOTDOT)) {
                advance(p);
                Expr *idx2 = parse_expr(p);
                if (!match(p, TOK_RBRACKET))
                    diag_error(p->diag, cur(p)->loc, "expected ']' to close slice expression");
                Expr *sl = expr_new(p->body, EX_SLICE, t->loc);
                sl->u.slice.base = e;
                sl->u.slice.lo = idx1;
                sl->u.slice.hi = idx2;
                e = sl;
            } else {
                if (!match(p, TOK_RBRACKET))
                    diag_error(p->diag, cur(p)->loc, "expected ']' to close index expression");
                Expr *ix = expr_new(p->body, EX_INDEX, t->loc);
                ix->u.index.base = e;
                ix->u.index.index = idx1;
                e = ix;
            }
            continue;
        }
        if (t->kind == TOK_DOT) {
            advance(p);
            Token *name = cur(p);
            if (!match(p, TOK_IDENT)) {
                diag_error(p->diag, name->loc, "expected a field name after '.', found %s",
                           tok_kind_name(name->kind));
                return e;
            }
            Expr *f = expr_new(p->body, EX_FIELD, t->loc);
            f->u.field.base = e;
            f->u.field.name = intern_text(p, name->text, name->text_len);
            e = f;
            continue;
        }
        if (t->kind == TOK_KW_AS) {
            advance(p);
            Type *to = parse_type(p);
            if (!to) return e;
            Expr *c = expr_new(p->body, EX_CAST, t->loc);
            c->u.cast.e = e;
            c->u.cast.to = to;
            e = c;
            continue;
        }
        if (t->kind == TOK_LBRACE && !p->no_struct_lit &&
            (e->kind == EX_IDENT || (e->kind == EX_FIELD && e->u.field.base->kind == EX_IDENT))) {
            advance(p);
            e = parse_struct_literal(p, e, prev(p));
            continue;
        }
        break;
    }
    return e;
}

static Expr *parse_unary(Parser *p) {
    Token *t = cur(p);
    if (t->kind == TOK_MINUS) {
        if (check2(p, TOK_INT)) {
            advance(p);
            Token *num = advance(p);
            Expr *e = expr_new(p->body, EX_INT, t->loc);
            e->u.intlit.ival = num->v.ival;
            e->u.intlit.neg = true;
            return e;
        }
        if (check2(p, TOK_FLOAT)) {
            advance(p);
            Token *num = advance(p);
            Expr *e = expr_new(p->body, EX_FLOAT, t->loc);
            e->u.floatlit.fval = -num->v.fval;
            return e;
        }
        advance(p);
        Expr *inner = parse_unary(p);
        if (!inner) return NULL;
        Expr *e = expr_new(p->body, EX_UNARY, t->loc);
        e->u.unary.op = UN_NEG;
        e->u.unary.e = inner;
        return e;
    }
    if (t->kind == TOK_BANG || t->kind == TOK_TILDE) {
        advance(p);
        Expr *inner = parse_unary(p);
        if (!inner) return NULL;
        Expr *e = expr_new(p->body, EX_UNARY, t->loc);
        e->u.unary.op = (t->kind == TOK_BANG) ? UN_NOT : UN_BITNOT;
        e->u.unary.e = inner;
        return e;
    }
    if (t->kind == TOK_STAR) {
        advance(p);
        Expr *inner = parse_unary(p);
        if (!inner) return NULL;
        Expr *e = expr_new(p->body, EX_DEREF, t->loc);
        e->u.deref = inner;
        return e;
    }
    if (t->kind == TOK_AMPERSAND) {
        advance(p);
        bool is_mut = false;
        if (check(p, TOK_KW_MUT)) { advance(p); is_mut = true; }
        Expr *inner = parse_unary(p);
        if (!inner) return NULL;
        Expr *e = expr_new(p->body, EX_ADDR, t->loc);
        e->u.addr.is_mut = is_mut;
        e->u.addr.e = inner;
        return e;
    }
    return parse_postfix(p);
}

static Expr *parse_expr_prec(Parser *p, int min_prec) {
    Expr *lhs = parse_unary(p);
    if (!lhs) return NULL;
    for (;;) {
        TokKind k = cur(p)->kind;
        int prec = bin_prec(k);
        if (prec == 0 || prec < min_prec) break;
        Token *opt = advance(p);
        Expr *rhs = parse_expr_prec(p, prec + 1);
        if (!rhs) return NULL;
        Expr *e = expr_new(p->body, EX_BINARY, opt->loc);
        e->u.binary.op = bin_from_tok(k);
        e->u.binary.l = lhs;
        e->u.binary.r = rhs;
        lhs = e;
    }
    return lhs;
}

static Expr *parse_expr(Parser *p) { return parse_expr_prec(p, 1); }

/* range expression for for-loops: expr '..' expr */
static Expr *parse_range_or_expr(Parser *p) {
    Expr *e = parse_expr(p);
    if (!e) return NULL;
    if (check(p, TOK_DOTDOT)) {
        Token *dot = advance(p);
        Expr *hi = parse_expr(p);
        if (!hi) return NULL;
        Expr *r = expr_new(p->body, EX_RANGE, dot->loc);
        r->u.range.lo = e;
        r->u.range.hi = hi;
        return r;
    }
    return e;
}

/* expression parse for positions where a following '{' is a body, not a
 * struct literal (if/while conditions) */
static Expr *parse_cond_expr(Parser *p) {
    bool saved = p->no_struct_lit;
    p->no_struct_lit = true;
    Expr *e = parse_expr(p);
    p->no_struct_lit = saved;
    return e;
}

/* ------------------------------------------------------------------ */
/* Statements                                                           */
/* ------------------------------------------------------------------ */

static Stmt *parse_stmt(Parser *p) {
    Token *t = cur(p);
    switch (t->kind) {
    case TOK_KW_LET: case TOK_KW_MUT: {
        advance(p);
        bool is_mut = t->kind == TOK_KW_MUT;
        if (!is_mut && check(p, TOK_KW_MUT)) {
            /* `let mut x: T = ...;` is accepted as a synonym of `mut x: T = ...;` */
            advance(p);
            is_mut = true;
        }
        Token *name = cur(p);
        char *vname = ident_text(p, name);
        if (!vname) return NULL;
        advance(p);
        Type *ty = NULL;
        if (match(p, TOK_COLON)) {
            ty = parse_type(p);
            if (!ty) return NULL;
        }
        Expr *init = NULL;
        if (match(p, TOK_EQ)) {
            init = parse_expr(p);
            if (!init) return NULL;
        }
        if (!match(p, TOK_SEMI)) {
            diag_error(p->diag, cur(p)->loc, "expected ';' after variable declaration, found %s",
                       tok_kind_name(cur(p)->kind));
            diag_hint(p->diag, "declarations must end with a semicolon");
        }
        Stmt *s = stmt_new(p->body, ST_VAR, t->loc);
        s->u.var.is_mut = is_mut;
        s->u.var.name = vname;
        s->u.var.ty = ty;
        s->u.var.init = init;
        return s;
    }
    case TOK_KW_IF: {
        advance(p);
        Expr *cond = parse_cond_expr(p);
        if (!cond) return NULL;
        Stmt *thenb = parse_block_stmts(p, "if body");
        Stmt *elseb = NULL;
        if (check(p, TOK_KW_ELSE)) {
            advance(p);
            if (check(p, TOK_KW_IF)) {
                elseb = parse_stmt(p);
            } else {
                elseb = parse_block_stmts(p, "else body");
            }
        }
        Stmt *s = stmt_new(p->body, ST_IF, t->loc);
        s->u.ifs.cond = cond;
        s->u.ifs.thenb = thenb;
        s->u.ifs.elseb = elseb;
        return s;
    }
    case TOK_KW_WHILE: {
        advance(p);
        Expr *cond = parse_cond_expr(p);
        if (!cond) return NULL;
        Stmt *body = parse_block_stmts(p, "while body");
        Stmt *s = stmt_new(p->body, ST_WHILE, t->loc);
        s->u.whiles.cond = cond;
        s->u.whiles.body = body;
        return s;
    }
    case TOK_KW_FOR: {
        advance(p);
        Token *var = cur(p);
        char *vname = ident_text(p, var);
        if (!vname) return NULL;
        advance(p);
        if (!match(p, TOK_KW_IN)) {
            diag_error(p->diag, cur(p)->loc, "expected 'in' after for-loop variable, found %s",
                       tok_kind_name(cur(p)->kind));
            return NULL;
        }
        bool saved = p->no_struct_lit;
        p->no_struct_lit = true;
        Expr *range = parse_range_or_expr(p);
        p->no_struct_lit = saved;
        if (!range) return NULL;
        Stmt *body = parse_block_stmts(p, "for body");
        Stmt *s = stmt_new(p->body, ST_FOR, t->loc);
        s->u.fors.varname = vname;
        s->u.fors.lo = (range->kind == EX_RANGE) ? range->u.range.lo : range;
        s->u.fors.hi = (range->kind == EX_RANGE) ? range->u.range.hi : NULL;
        s->u.fors.body = body;
        return s;
    }
    case TOK_KW_RETURN: {
        advance(p);
        Expr *val = NULL;
        if (!check(p, TOK_SEMI) && !check(p, TOK_RBRACE)) {
            val = parse_expr(p);
            if (!val) return NULL;
        }
        if (!match(p, TOK_SEMI))
            diag_error(p->diag, cur(p)->loc, "expected ';' after return statement, found %s",
                       tok_kind_name(cur(p)->kind));
        Stmt *s = stmt_new(p->body, ST_RETURN, t->loc);
        s->u.ret_expr = val;
        return s;
    }
    case TOK_KW_BREAK: {
        advance(p);
        if (!match(p, TOK_SEMI))
            diag_error(p->diag, cur(p)->loc, "expected ';' after 'break'");
        return stmt_new(p->body, ST_BREAK, t->loc);
    }
    case TOK_KW_CONTINUE: {
        advance(p);
        if (!match(p, TOK_SEMI))
            diag_error(p->diag, cur(p)->loc, "expected ';' after 'continue'");
        return stmt_new(p->body, ST_CONTINUE, t->loc);
    }
    case TOK_KW_DEFER: {
        advance(p);
        Stmt *inner = parse_stmt(p);
        if (!inner) return NULL;
        if (inner->kind != ST_EXPR && inner->kind != ST_ASSIGN &&
            inner->kind != ST_COMPOUND && inner->kind != ST_BLOCK) {
            diag_error(p->diag, inner->loc, "deferred action must be an expression, assignment, or block");
            return NULL;
        }
        Stmt *s = stmt_new(p->body, ST_DEFER, t->loc);
        s->u.defer_stmt = inner;
        return s;
    }
    case TOK_KW_UNSAFE: {
        advance(p);
        Stmt *body = parse_block_stmts(p, "unsafe block");
        Stmt *s = stmt_new(p->body, ST_UNSAFE, t->loc);
        s->u.unsafe_block = body;
        return s;
    }
    case TOK_LBRACE: {
        return parse_block_stmts(p, "block");
    }
    case TOK_SEMI: {
        advance(p);
        return parse_stmt(p);
    }
    default: {
        Expr *e = parse_expr(p);
        if (!e) return NULL;
        TokKind k = cur(p)->kind;
        if (k == TOK_EQ) {
            advance(p);
            Expr *value = parse_expr(p);
            if (!value) return NULL;
            if (!match(p, TOK_SEMI))
                diag_error(p->diag, cur(p)->loc, "expected ';' after assignment, found %s",
                           tok_kind_name(cur(p)->kind));
            Stmt *s = stmt_new(p->body, ST_ASSIGN, t->loc);
            s->u.assign.target = e;
            s->u.assign.value = value;
            return s;
        }
        if (k == TOK_PLUSEQ || k == TOK_MINUSEQ || k == TOK_STAREQ ||
            k == TOK_SLASHEQ || k == TOK_PERCENTEQ) {
            advance(p);
            BinOp op = BIN_ADD;
            switch (k) {
            case TOK_PLUSEQ: op = BIN_ADD; break;
            case TOK_MINUSEQ: op = BIN_SUB; break;
            case TOK_STAREQ: op = BIN_MUL; break;
            case TOK_SLASHEQ: op = BIN_DIV; break;
            case TOK_PERCENTEQ: op = BIN_MOD; break;
            default: break;
            }
            Expr *value = parse_expr(p);
            if (!value) return NULL;
            if (!match(p, TOK_SEMI))
                diag_error(p->diag, cur(p)->loc, "expected ';' after compound assignment, found %s",
                           tok_kind_name(cur(p)->kind));
            Stmt *s = stmt_new(p->body, ST_COMPOUND, t->loc);
            s->u.compound.op = op;
            s->u.compound.target = e;
            s->u.compound.value = value;
            return s;
        }
        if (!match(p, TOK_SEMI)) {
            diag_error(p->diag, cur(p)->loc, "expected ';' after expression statement, found %s",
                       tok_kind_name(cur(p)->kind));
        }
        Stmt *s = stmt_new(p->body, ST_EXPR, t->loc);
        s->u.expr = e;
        return s;
    }
    }
}

/* Parses '{' stmt* '}'. The opening '{' must NOT be consumed by the caller. */
static Stmt *parse_block_stmts(Parser *p, const char *ctx) {
    Token *lbrace = cur(p);
    if (!match(p, TOK_LBRACE)) {
        diag_error(p->diag, lbrace->loc, "expected '{' to begin %s, found %s",
                   ctx, tok_kind_name(lbrace->kind));
        static const TokKind stops[] = { TOK_RBRACE, TOK_EOF };
        synchronize(p, stops, 2);
        match(p, TOK_RBRACE);
        Stmt *blk = stmt_new(p->body, ST_BLOCK, lbrace->loc);
        blk->u.block.stmts = NULL;
        blk->u.block.n = 0;
        return blk;
    }
    Stmt *blk = stmt_new(p->body, ST_BLOCK, lbrace->loc);
    PtrList stmts; ptrlist_init(&stmts, p->body);
    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
        Stmt *s = parse_stmt(p);
        if (s) ptrlist_push(&stmts, s);
        else if (!check(p, TOK_EOF)) advance(p);
    }
    if (!match(p, TOK_RBRACE)) {
        diag_error(p->diag, cur(p)->loc, "expected '}' to close %s, found %s",
                   ctx, tok_kind_name(cur(p)->kind));
    }
    blk->u.block.stmts = (Stmt **)stmts.items;
    blk->u.block.n = stmts.count;
    return blk;
}

/* ------------------------------------------------------------------ */
/* Top-level declarations                                               */
/* ------------------------------------------------------------------ */

static void parse_import(Parser *p, Token *kw) {
    Token *t = cur(p);
    if (!match(p, TOK_IDENT)) {
        diag_error(p->diag, t->loc, "expected module name after 'import', found %s",
                   tok_kind_name(t->kind));
        static const TokKind stops[] = { TOK_SEMI, TOK_EOF, TOK_KW_FN, TOK_KW_STRUCT };
        synchronize(p, stops, 4);
        match(p, TOK_SEMI);
        return;
    }
    char *name = intern_text(p, prev(p)->text, prev(p)->text_len);
    if (!match(p, TOK_SEMI))
        diag_error(p->diag, cur(p)->loc, "expected ';' after import statement");
    Decl *d = decl_new(p->arena, DECL_IMPORT, kw->loc);
    d->u.im = (ImportDecl *)arena_calloc(p->arena, sizeof(ImportDecl));
    d->u.im->module = name;
    d->u.im->loc = kw->loc;
    prog_add_decl(p, d);
}

static StructDecl *parse_struct(Parser *p) {
    Token *t = cur(p);
    advance(p); /* 'struct' */
    Token *name_tok = cur(p);
    char *name = ident_text(p, name_tok);
    if (!name) return NULL;
    advance(p);
    StructDecl *sd = (StructDecl *)arena_calloc(p->arena, sizeof(StructDecl));
    sd->name = name;
    sd->loc = t->loc;
    PtrList fields; ptrlist_init(&fields, p->arena);
    if (!match(p, TOK_LBRACE)) {
        diag_error(p->diag, cur(p)->loc, "expected '{' to begin struct body, found %s",
                   tok_kind_name(cur(p)->kind));
        return sd;
    }
    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
        Token *fname_tok = cur(p);
        char *fname = ident_text(p, fname_tok);
        if (!fname) { advance(p); continue; }
        advance(p);
        if (!match(p, TOK_COLON)) {
            diag_error(p->diag, cur(p)->loc, "expected ':' after struct field name, found %s",
                       tok_kind_name(cur(p)->kind));
            static const TokKind stops[] = { TOK_RBRACE, TOK_COMMA, TOK_EOF };
            synchronize(p, stops, 3);
            match(p, TOK_COMMA);
            continue;
        }
        Type *fty = parse_type(p);
        if (!fty) {
            static const TokKind stops[] = { TOK_RBRACE, TOK_COMMA, TOK_EOF };
            synchronize(p, stops, 3);
            match(p, TOK_COMMA);
            continue;
        }
        FieldDecl *fd = (FieldDecl *)arena_calloc(p->arena, sizeof(FieldDecl));
        fd->name = fname;
        fd->loc = fname_tok->loc;
        fd->ty = fty;
        ptrlist_push(&fields, fd);
        if (!check(p, TOK_RBRACE) && !match(p, TOK_COMMA)) {
            diag_error(p->diag, cur(p)->loc, "expected ',' or '}' after struct field, found %s",
                       tok_kind_name(cur(p)->kind));
            static const TokKind stops[] = { TOK_RBRACE, TOK_EOF };
            synchronize(p, stops, 2);
        }
    }
    if (!match(p, TOK_RBRACE))
        diag_error(p->diag, cur(p)->loc, "expected '}' to close struct body");
    sd->fields = (FieldDecl **)fields.items;
    sd->nfields = fields.count;
    return sd;
}

static FnDecl *parse_fn(Parser *p, bool is_extern) {
    Token *t = cur(p);
    advance(p); /* 'fn' */
    Token *name_tok = cur(p);
    char *name = ident_text(p, name_tok);
    if (!name) return NULL;
    advance(p);
    FnDecl *fd = (FnDecl *)arena_calloc(p->arena, sizeof(FnDecl));
    fd->name = name;
    fd->loc = t->loc;
    fd->is_extern = is_extern;
    fd->ret = ty_void();

    PtrList params; ptrlist_init(&params, p->arena);
    if (!match(p, TOK_LPAREN)) {
        diag_error(p->diag, cur(p)->loc, "expected '(' after function name, found %s",
                   tok_kind_name(cur(p)->kind));
        return fd;
    }
    while (!check(p, TOK_RPAREN) && !check(p, TOK_EOF)) {
        Token *pt = cur(p);
        bool is_mut = false;
        if (check(p, TOK_KW_MUT)) { advance(p); is_mut = true; }
        char *pname = ident_text(p, cur(p));
        if (!pname) {
            static const TokKind stops[] = { TOK_COMMA, TOK_RPAREN, TOK_EOF };
            synchronize(p, stops, 3);
            match(p, TOK_COMMA);
            continue;
        }
        advance(p);
        if (!match(p, TOK_COLON)) {
            diag_error(p->diag, cur(p)->loc, "expected ':' after parameter name, found %s",
                       tok_kind_name(cur(p)->kind));
            break;
        }
        Type *pty = parse_type(p);
        if (!pty) break;
        Param *pm = (Param *)arena_calloc(p->arena, sizeof(Param));
        pm->name = pname;
        pm->loc = pt->loc;
        pm->is_mut = is_mut;
        pm->ty = pty;
        ptrlist_push(&params, pm);
        if (!match(p, TOK_COMMA) && !check(p, TOK_RPAREN)) {
            diag_error(p->diag, cur(p)->loc, "expected ',' or ')' in parameter list, found %s",
                       tok_kind_name(cur(p)->kind));
            break;
        }
    }
    if (!match(p, TOK_RPAREN))
        diag_error(p->diag, cur(p)->loc, "expected ')' to close parameter list");
    fd->params = (Param **)params.items;
    fd->nparams = params.count;

    if (match(p, TOK_ARROW)) {
        Type *ret = parse_type(p);
        if (!ret) return fd;
        fd->ret = ret;
    }

    if (is_extern) {
        if (!match(p, TOK_SEMI))
            diag_error(p->diag, cur(p)->loc, "expected ';' after extern function declaration");
        fd->body = NULL;
        return fd;
    }

    if (p->headers_only) {
        fd->body_tok = (uint32_t)p->pos;
        skip_block_tokens(p, cur(p));
        return fd;
    }
    fd->body = parse_block_stmts(p, "function body");
    return fd;
}

Program *parse_tokens(Arena *arena, TokList *toks, const char *filename,
                      const char *module_name, Diag *diag) {
    return parse_tokens_into(arena, arena, toks, filename, module_name, diag);
}

static Program *parse_tokens_impl(Arena *arena, Arena *body, TokList *toks,
                                 const char *filename, const char *module_name,
                                 Diag *diag, bool headers_only) {
    types_init(arena);
    Parser p;
    memset(&p, 0, sizeof p);
    p.toks = toks->toks;
    p.count = toks->count;
    p.pos = 0;
    p.arena = arena;
    p.body = body;
    p.diag = diag;
    p.filename = filename;
    p.module_name = module_name;
    p.headers_only = headers_only;
    p.prog = program_new(arena, filename, module_name);

    while (!check(&p, TOK_EOF)) {
        Token *t = cur(&p);
        if (check(&p, TOK_KW_IMPORT)) {
            advance(&p);
            parse_import(&p, t);
            continue;
        }
        if (check(&p, TOK_KW_STRUCT)) {
            StructDecl *sd = parse_struct(&p);
            if (sd) {
                Decl *d = decl_new(arena, DECL_STRUCT, sd->loc);
                d->u.st = sd;
                prog_add_decl(&p, d);
            }
            continue;
        }
        bool is_extern = false;
        if (check(&p, TOK_KW_EXTERN)) {
            advance(&p);
            if (!check(&p, TOK_KW_FN)) {
                diag_error(diag, t->loc, "'extern' must be followed by 'fn'");
                static const TokKind stops[] = { TOK_KW_FN, TOK_KW_STRUCT, TOK_KW_IMPORT, TOK_EOF };
                synchronize(&p, stops, 4);
                continue;
            }
            is_extern = true;
        }
        if (check(&p, TOK_KW_FN)) {
            FnDecl *fd = parse_fn(&p, is_extern);
            if (fd) {
                Decl *d = decl_new(arena, DECL_FN, fd->loc);
                d->u.fn = fd;
                prog_add_decl(&p, d);
            }
            continue;
        }
        diag_error(diag, t->loc,
                   "expected a declaration (fn, struct, or import) at file scope, found %s",
                   tok_kind_name(t->kind));
        static const TokKind stops[] = { TOK_KW_FN, TOK_KW_STRUCT, TOK_KW_IMPORT, TOK_EOF };
        synchronize(&p, stops, 4);
    }
    return p.prog;
}

Program *parse_tokens_into(Arena *arena, Arena *body, TokList *toks,
                          const char *filename, const char *module_name,
                          Diag *diag) {
    return parse_tokens_impl(arena, body, toks, filename, module_name, diag, false);
}

Program *parse_tokens_headers(Arena *arena, TokList *toks, const char *filename,
                             const char *module_name, Diag *diag) {
    return parse_tokens_impl(arena, arena, toks, filename, module_name, diag, true);
}

bool parse_fn_body(Arena *decl_arena, Arena *body, TokList *toks, FnDecl *fd,
                   const char *filename, const char *module_name, Diag *diag) {
    if (!fd || fd->body_tok == 0 || fd->body_tok >= toks->count) return false;
    Parser p;
    memset(&p, 0, sizeof p);
    p.toks = toks->toks;
    p.count = toks->count;
    p.pos = fd->body_tok;
    p.arena = decl_arena;   /* identifiers interned with the declarations */
    p.body = body;
    p.diag = diag;
    p.filename = filename;
    p.module_name = module_name;
    fd->body = parse_block_stmts(&p, "function body");
    return fd->body != NULL;
}
